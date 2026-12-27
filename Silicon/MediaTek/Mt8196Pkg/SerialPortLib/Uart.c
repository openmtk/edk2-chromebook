// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Library/IoLib.h>
#include <Library/SerialPortLib.h>

// MT8196 UART0 uses a four-byte register stride. Preserve coreboot's
// fractional divisor and clock settings.
#define UART  0x16000000
#define LSR   (UART + 0x14)

RETURN_STATUS EFIAPI
SerialPortInitialize (VOID)
{
  return RETURN_SUCCESS;
}

BOOLEAN EFIAPI
SerialPortPoll (VOID)
{
  return (MmioRead32 (LSR) & BIT0) != 0;
}

UINTN EFIAPI
SerialPortRead (UINT8 *Buffer, UINTN Count)
{
  UINTN Index;

  for (Index = 0; Index < Count && SerialPortPoll (); Index++) {
    Buffer[Index] = MmioRead32 (UART);
  }

  return Index;
}

UINTN EFIAPI
SerialPortWrite (UINT8 *Buffer, UINTN Count)
{
  UINTN Index;
  UINTN Retry;

  for (Index = 0; Index < Count; Index++) {
    for (Retry = 100000; !(MmioRead32 (LSR) & BIT5); Retry--) {
      if (Retry == 0) {
        return Index;
      }
    }

    MmioWrite32 (UART, Buffer[Index]);
  }

  return Count;
}

RETURN_STATUS EFIAPI
SerialPortSetControl (UINT32 Control)
{
  return Control == 0 ? RETURN_SUCCESS : RETURN_UNSUPPORTED;
}

RETURN_STATUS EFIAPI
SerialPortGetControl (UINT32 *Control)
{
  *Control = SerialPortPoll () ? 0 : EFI_SERIAL_INPUT_BUFFER_EMPTY;
  if (MmioRead32 (LSR) & BIT6) {
    *Control |= EFI_SERIAL_OUTPUT_BUFFER_EMPTY;
  }

  return RETURN_SUCCESS;
}

RETURN_STATUS EFIAPI
SerialPortSetAttributes (
  UINT64 *Baud, UINT32 *Depth, UINT32 *Timeout, EFI_PARITY_TYPE *Parity,
  UINT8 *Bits, EFI_STOP_BITS_TYPE *Stop
  )
{
  *Baud = 115200;
  *Depth = 1;
  *Bits = 8;
  *Parity = NoParity;
  *Stop = OneStopBit;
  return RETURN_SUCCESS;
}
