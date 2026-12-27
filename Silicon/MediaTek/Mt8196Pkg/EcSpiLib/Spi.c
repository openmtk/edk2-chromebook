// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/ChromeEcTransportLib.h>
#include <Library/CorebootTableLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>
#include <Library/BaseMemoryLib.h>

#define SPI1       0x16130000
#define COMMAND    (SPI1 + 0x18)
#define GPIO       0x1002d000
#define SPI1_CS    BIT15  // GPIO 111

EFI_STATUS
EcInterruptPending (BOOLEAN *Pending)
{
  CONST struct cb_gpio *Pin = CorebootGpio ("EC interrupt");

  if ((Pin == NULL) || (Pin->port >= 271) || (Pin->polarity > 1)) {
    return EFI_UNSUPPORTED;
  }

  *Pending = ((MmioRead32 (GPIO + 0x200 + 16 * (Pin->port / 32)) >>
               (Pin->port % 32)) & 1) == Pin->polarity;
  return EFI_SUCCESS;
}

// A single FIFO packet, up to 32 bytes. Keep CS asserted and the
// controller paused across the request, frame marker and response.
STATIC
BOOLEAN
Transfer (UINT8 *Bytes, UINTN Count, BOOLEAN Start)
{
  UINT32 Words[8] = { 0 };
  UINTN Index;
  UINTN Retry;

  CopyMem (Words, Bytes, Count);
  MmioAndThenOr32 (SPI1 + 4, ~0x03ffff00U, (Count - 1) << 16);
  for (Index = 0; Index < (Count + 3) / 4; Index++) {
    MmioWrite32 (SPI1 + 0x10, Words[Index]);
  }

  MmioOr32 (COMMAND, Start ? BIT0 : BIT1);
  for (Retry = 0; Retry < 1000; Retry++) {
    if ((MmioRead32 (SPI1 + 0x20) & BIT0) && (MmioRead32 (SPI1 + 0x1c) & 3)) {
      for (Index = 0; Index < (Count + 3) / 4; Index++) {
        Words[Index] = MmioRead32 (SPI1 + 0x14);
      }

      CopyMem (Bytes, Words, Count);
      return TRUE;
    }

    MicroSecondDelay (1);
  }

  return FALSE;
}

EFI_STATUS
EcExchange (UINT8 *Packet, UINTN RequestSize, UINTN ResponseSize)
{
  UINT8 Byte;
  UINTN Retry;
  EFI_STATUS Status = EFI_TIMEOUT;

  if ((RequestSize == 0) || (RequestSize > 32) || (ResponseSize == 0) || (ResponseSize > 32)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  MmioAndThenOr32 (COMMAND, ~(BIT10 | BIT11), BIT4);
  MmioWrite32 (GPIO + 0x138, SPI1_CS);
  MicroSecondDelay (100);
  if (Transfer (Packet, RequestSize, TRUE)) {
    for (Retry = 0; Retry < 500; Retry++) {
      Byte = 0xff;
      if (!Transfer (&Byte, 1, FALSE) || (Byte == 0xfb) || (Byte == 0xfc)) {
        break;
      }

      if (Byte == 0xec) {
        SetMem (Packet, ResponseSize, 0xff);
        if (Transfer (Packet, ResponseSize, FALSE)) {
          Status = EFI_SUCCESS;
        }

        break;
      }

      MicroSecondDelay (10);
    }
  }

  MmioOr32 (COMMAND, BIT2);
  MmioAnd32 (COMMAND, ~(BIT2 | BIT4));
  MmioWrite32 (GPIO + 0x134, SPI1_CS);
  // Allow the EC to rearm even when the next caller is another DXE driver.
  MicroSecondDelay (200);
  return Status;
}
