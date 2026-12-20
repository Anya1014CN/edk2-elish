/** @file
  Polled FIFO transport for the elish QUP0 SE4 SPI master.

  Hardware reference: Linux spi-geni-qcom and lgs3137's elish-touch.
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include "ElishTouch.h"

#include <Library/DebugLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/EFIClock.h>
#include <Protocol/EFITlmm.h>

#define GENI_BASE           0x00990000U
#define GENI_FORCE_DEFAULT  0x020U
#define GENI_OUTPUT_CTRL    0x024U
#define GENI_CGC_CTRL       0x028U
#define GENI_STATUS         0x040U
#define GENI_M_CLK_CFG      0x048U
#define GENI_S_CLK_CFG      0x04CU
#define GENI_FW_REVISION    0x068U
#define GENI_CLK_SEL        0x07CU
#define SPI_CPHA            0x224U
#define SPI_LOOPBACK        0x22CU
#define SPI_CPOL            0x230U
#define SPI_CS_INVERT       0x24CU
#define SPI_CS_SELECT       0x250U
#define GENI_BYTE_GRAN      0x254U
#define GENI_DMA_MODE       0x258U
#define SPI_TRANS_CFG       0x25CU
#define GENI_TX_PACK_0      0x260U
#define GENI_TX_PACK_1      0x264U
#define SPI_WORD_LEN        0x268U
#define SPI_TX_LEN          0x26CU
#define SPI_RX_LEN          0x270U
#define SPI_CMD_DELAY       0x274U
#define GENI_RX_PACK_0      0x284U
#define GENI_RX_PACK_1      0x288U
#define GENI_M_CMD          0x600U
#define GENI_M_CMD_CTRL     0x604U
#define GENI_M_IRQ_STATUS   0x610U
#define GENI_M_IRQ_ENABLE   0x614U
#define GENI_M_IRQ_CLEAR    0x618U
#define GENI_S_IRQ_CLEAR    0x648U
#define GENI_TX_FIFO        0x700U
#define GENI_RX_FIFO        0x780U
#define GENI_TX_STATUS      0x800U
#define GENI_RX_STATUS      0x804U
#define GENI_TX_WATERMARK   0x80CU
#define GENI_RX_WATERMARK   0x810U
#define GENI_RX_READY       0x814U
#define GENI_DMA_TX_CLEAR   0xC44U
#define GENI_DMA_RX_CLEAR   0xD44U
#define GENI_GSI_ENABLE     0xE18U
#define GENI_IRQ_ENABLE     0xE1CU
#define GENI_TX_PARAMS      0xE24U
#define GENI_RX_PARAMS      0xE28U
#define GENI_DMA_CFG        0xE30U

#define M_ACTIVE            BIT0
#define M_ABORT             BIT1
#define M_DONE              BIT0
#define M_ERROR             (BIT1 | BIT2 | BIT3 | BIT4 | BIT5 | BIT24 | BIT25 | BIT28 | BIT29)
#define M_RX_FLAGS          (BIT26 | BIT27)
#define M_TX_FLAG           BIT30
#define FIFO_DEPTH(Params)  (((Params) >> 16) & 0x3FU)
#define FIFO_WIDTH(Params)  (((Params) >> 24) & 0x3FU)
#define RX_WORDS_MASK       0x01FFFFFFU
#define TX_WORDS_MASK       0x0FFFFFFFU
#define SPI_TX_ONLY         1U
#define SPI_FULL_DUPLEX     3U
#define SPI_CLOCK_SOURCE    19200000U
#define SPI_CLOCK_DIVIDER   2U
#define SPI_POLLS           3000U

STATIC CONST CHAR8  *CONST mClockNames[] = {
  "gcc_qupv3_wrap_0_m_ahb_clk",
  "gcc_qupv3_wrap_0_s_ahb_clk",
  "gcc_qupv3_wrap0_s4_clk",
};

STATIC CONST UINT32  mSpiPins[] = {
  EFI_GPIO_CFG (8, 1, GPIO_INPUT, GPIO_NO_PULL, GPIO_6MA),
  EFI_GPIO_CFG (9, 1, GPIO_INPUT, GPIO_NO_PULL, GPIO_6MA),
  EFI_GPIO_CFG (10, 1, GPIO_INPUT, GPIO_NO_PULL, GPIO_6MA),
  EFI_GPIO_CFG (11, 1, GPIO_INPUT, GPIO_NO_PULL, GPIO_6MA),
};

STATIC EFI_CLOCK_PROTOCOL      *mClock;
STATIC EFI_QCOM_TLMM_PROTOCOL  *mTlmm;
STATIC UINTN                   mClockIds[ARRAY_SIZE (mClockNames)];
STATIC UINTN                   mClocksOn;
STATIC UINTN                   mPinsConfigured;
STATIC UINT32                  mTxDepth;
STATIC UINT32                  mRxDepth;

STATIC
VOID
AbortCommand (
  VOID
  )
{
  if ((MmioRead32 (GENI_BASE + GENI_STATUS) & M_ACTIVE) != 0) {
    MmioWrite32 (GENI_BASE + GENI_M_CMD_CTRL, M_ABORT);
    for (UINTN Poll = 0; Poll < 100; Poll++) {
      if ((MmioRead32 (GENI_BASE + GENI_STATUS) & M_ACTIVE) == 0) {
        break;
      }

      MicroSecondDelay (1);
    }
  }

  MmioWrite32 (GENI_BASE + GENI_M_IRQ_CLEAR, MAX_UINT32);
}

VOID
ElishSpiStop (
  VOID
  )
{
  while (mPinsConfigured != 0) {
    mTlmm->ConfigGpio (mSpiPins[--mPinsConfigured], TLMM_GPIO_DISABLE);
  }

  while (mClocksOn != 0) {
    mClock->DisableClock (mClock, mClockIds[--mClocksOn]);
  }
}

EFI_STATUS
ElishSpiStart (
  VOID
  )
{
  EFI_STATUS  Status;
  UINT32      ActualRate;

  Status = gBS->LocateProtocol (&gEfiClockProtocolGuid, NULL, (VOID **)&mClock);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Status = gBS->LocateProtocol (&gQcomTlmmProtocolGuid, NULL, (VOID **)&mTlmm);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  for (UINTN Index = 0; Index < ARRAY_SIZE (mClockNames); Index++) {
    Status = mClock->GetClockID (mClock, mClockNames[Index], &mClockIds[Index]);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    if (Index == ARRAY_SIZE (mClockNames) - 1) {
      Status = mClock->SetClockFreqHz (
                         mClock, mClockIds[Index], SPI_CLOCK_SOURCE,
                         EFI_CLOCK_FREQUENCY_HZ_EXACT, &ActualRate
                         );
      if (EFI_ERROR (Status)) {
        return Status;
      }
    }

    Status = mClock->EnableClock (mClock, mClockIds[Index]);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    mClocksOn++;
  }

  for (UINTN Index = 0; Index < ARRAY_SIZE (mSpiPins); Index++) {
    Status = mTlmm->ConfigGpio (mSpiPins[Index], TLMM_GPIO_ENABLE);
    if (EFI_ERROR (Status)) {
      return Status;
    }

    mPinsConfigured++;
  }

  return ElishSpiConfigure ();
}

EFI_STATUS
ElishSpiConfigure (
  VOID
  )
{
  UINT32 Revision;
  UINT32 TxParams;
  UINT32 RxParams;
  UINT32 Packing[2];

  // The stock boot chain must have loaded the SPI serial-engine firmware.
  Revision = MmioRead32 (GENI_BASE + GENI_FW_REVISION);
  TxParams = MmioRead32 (GENI_BASE + GENI_TX_PARAMS);
  RxParams = MmioRead32 (GENI_BASE + GENI_RX_PARAMS);
  mTxDepth = FIFO_DEPTH (TxParams);
  mRxDepth = FIFO_DEPTH (RxParams);
  if ((((Revision >> 8) & 0xFFU) != 1) || (mTxDepth < 4) || (mRxDepth < 4) ||
      (FIFO_WIDTH (TxParams) != 32) || (FIFO_WIDTH (RxParams) != 32)) {
    DEBUG ((DEBUG_ERROR, "ElishTouch: SE4 revision %08x, FIFO %08x/%08x\n", Revision, TxParams, RxParams));
    return EFI_UNSUPPORTED;
  }

  if ((MmioRead32 (GENI_BASE + GENI_STATUS) & M_ACTIVE) != 0) {
    AbortCommand ();
    if ((MmioRead32 (GENI_BASE + GENI_STATUS) & M_ACTIVE) != 0) {
      return EFI_NOT_READY;
    }
  }

  for (UINT32 Word = 0; Word < mRxDepth; Word++) {
    if ((MmioRead32 (GENI_BASE + GENI_RX_STATUS) & RX_WORDS_MASK) == 0) {
      break;
    }

    MmioRead32 (GENI_BASE + GENI_RX_FIFO);
  }

  MmioOr32 (GENI_BASE + GENI_CGC_CTRL, 0x7FU);
  MmioOr32 (GENI_BASE + GENI_DMA_CFG, 0xFU);
  MmioWrite32 (GENI_BASE + GENI_OUTPUT_CTRL, 0x7FU);
  MmioWrite32 (GENI_BASE + GENI_FORCE_DEFAULT, BIT0);
  MmioWrite32 (GENI_BASE + GENI_M_IRQ_CLEAR, MAX_UINT32);
  MmioWrite32 (GENI_BASE + GENI_S_IRQ_CLEAR, MAX_UINT32);
  MmioWrite32 (GENI_BASE + GENI_DMA_TX_CLEAR, MAX_UINT32);
  MmioWrite32 (GENI_BASE + GENI_DMA_RX_CLEAR, MAX_UINT32);
  MmioWrite32 (GENI_BASE + GENI_GSI_ENABLE, 0);
  MmioAnd32 (GENI_BASE + GENI_DMA_MODE, ~BIT0);
  MmioAnd32 (GENI_BASE + GENI_IRQ_ENABLE, ~(BIT0 | BIT1 | BIT2 | BIT3));
  MmioWrite32 (GENI_BASE + GENI_M_IRQ_ENABLE, M_DONE | M_ERROR | M_RX_FLAGS | M_TX_FLAG);
  MmioWrite32 (GENI_BASE + GENI_TX_WATERMARK, 0);
  MmioWrite32 (GENI_BASE + GENI_RX_WATERMARK, 1);
  MmioWrite32 (GENI_BASE + GENI_RX_READY, mRxDepth - 2);

  // SPI mode 0, CS0 active low, 8-bit words packed into 32-bit FIFO entries.
  MmioWrite32 (GENI_BASE + SPI_LOOPBACK, 0);
  MmioWrite32 (GENI_BASE + SPI_CS_SELECT, 0);
  MmioWrite32 (GENI_BASE + SPI_CS_INVERT, 0);
  MmioWrite32 (GENI_BASE + SPI_CPHA, 0);
  MmioWrite32 (GENI_BASE + SPI_CPOL, 0);
  MmioWrite32 (GENI_BASE + SPI_WORD_LEN, 8 - 4);
  MmioAnd32 (GENI_BASE + SPI_TRANS_CFG, ~BIT1);
  MmioWrite32 (GENI_BASE + SPI_CMD_DELAY, 0);
  Packing[0] = ((7U << 5) | 0x1EU) | (((15U << 5) | 0x1EU) << 10);
  Packing[1] = ((23U << 5) | 0x1EU) | (((31U << 5) | 0x1FU) << 10);
  MmioWrite32 (GENI_BASE + GENI_TX_PACK_0, Packing[0]);
  MmioWrite32 (GENI_BASE + GENI_TX_PACK_1, Packing[1]);
  MmioWrite32 (GENI_BASE + GENI_RX_PACK_0, Packing[0]);
  MmioWrite32 (GENI_BASE + GENI_RX_PACK_1, Packing[1]);
  MmioWrite32 (GENI_BASE + GENI_BYTE_GRAN, 0);
  MmioWrite32 (GENI_BASE + GENI_CLK_SEL, 0);
  MmioWrite32 (GENI_BASE + GENI_M_CLK_CFG, (SPI_CLOCK_DIVIDER << 4) | BIT0);
  MmioWrite32 (GENI_BASE + GENI_S_CLK_CFG, (SPI_CLOCK_DIVIDER << 4) | BIT0);
  return EFI_SUCCESS;
}

EFI_STATUS
ElishSpiTransfer (
  IN CONST UINT8  *Tx,
  OUT UINT8       *Rx OPTIONAL,
  IN UINTN        Length
  )
{
  UINTN       Sent;
  UINTN       Received;
  UINT32      Irq;
  EFI_STATUS  Status;

  if ((Length == 0) || (Length > ELISH_SPI_MAX_TRANSFER)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((MmioRead32 (GENI_BASE + GENI_STATUS) & M_ACTIVE) != 0) {
    AbortCommand ();
    return EFI_NOT_READY;
  }

  Sent     = 0;
  Received = 0;
  Status   = EFI_TIMEOUT;
  MmioWrite32 (GENI_BASE + GENI_M_IRQ_CLEAR, MAX_UINT32);
  MmioWrite32 (GENI_BASE + SPI_TX_LEN, (UINT32)Length);
  MmioWrite32 (GENI_BASE + SPI_RX_LEN, (Rx == NULL) ? 0 : (UINT32)Length);
  MmioWrite32 (GENI_BASE + GENI_M_CMD, ((Rx == NULL) ? SPI_TX_ONLY : SPI_FULL_DUPLEX) << 27);

  for (UINTN Poll = 0; Poll < SPI_POLLS; Poll++) {
    Irq = MmioRead32 (GENI_BASE + GENI_M_IRQ_STATUS);
    if ((Irq & M_ERROR) != 0) {
      Status = EFI_DEVICE_ERROR;
      break;
    }

    if (Rx != NULL) {
      UINT32 Words = MmioRead32 (GENI_BASE + GENI_RX_STATUS) & RX_WORDS_MASK;
      if (Words > mRxDepth) {
        Status = EFI_DEVICE_ERROR;
        break;
      }

      for (UINT32 Index = 0; Index < Words; Index++) {
        UINT32 Word = MmioRead32 (GENI_BASE + GENI_RX_FIFO);
        for (UINTN Byte = 0; (Byte < 4) && (Received < Length); Byte++) {
          Rx[Received++] = (UINT8)(Word >> (8 * Byte));
        }
      }
    }

    if ((Irq & M_DONE) != 0) {
      if ((Sent == Length) && ((Rx == NULL) || (Received == Length))) {
        MmioWrite32 (GENI_BASE + GENI_M_IRQ_CLEAR, MAX_UINT32);
        return EFI_SUCCESS;
      }

      Status = EFI_DEVICE_ERROR;
      break;
    }

    UINT32 InFifo = MmioRead32 (GENI_BASE + GENI_TX_STATUS) & TX_WORDS_MASK;
    while ((Sent < Length) && (InFifo < mTxDepth - 1) &&
           ((Rx == NULL) || (Sent - Received < 4 * (mRxDepth - 1)))) {
      UINT32 Word = 0;
      for (UINTN Byte = 0; (Byte < 4) && (Sent < Length); Byte++) {
        Word |= (UINT32)Tx[Sent++] << (8 * Byte);
      }

      MmioWrite32 (GENI_BASE + GENI_TX_FIFO, Word);
      InFifo++;
    }

    MmioWrite32 (GENI_BASE + GENI_M_IRQ_CLEAR, Irq & (M_RX_FLAGS | M_TX_FLAG));
    MicroSecondDelay (1);
  }

  AbortCommand ();
  return Status;
}
