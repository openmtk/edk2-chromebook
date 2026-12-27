// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Library/ChromeEcLib.h>
#include <Library/ChromeEcTransportLib.h>
#include <Library/BaseLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/UefiBootServicesTableLib.h>

#define HEADER_SIZE             8
#define EC_RES_SUCCESS          0
#define EC_RES_INVALID_COMMAND  1
#define EC_RES_INVALID_VERSION  6
#define EC_RES_UNAVAILABLE      9

STATIC
EFI_STATUS
DecodeResponse (CONST UINT8 *Packet, VOID *Output, UINTN *OutputSize)
{
  UINTN Length = Packet[4] | ((UINTN)Packet[5] << 8);

  // The SPI transport clocks the maximum reply. Only the bytes named
  // in the response header participate in the checksum.
  if ((Packet[0] != 3) || (Packet[6] != 0) || (Packet[7] != 0) ||
      (Length > *OutputSize) || (CalculateSum8 (Packet, HEADER_SIZE + Length) != 0)) {
    return EFI_COMPROMISED_DATA;
  }

  switch (Packet[2] | (Packet[3] << 8)) {
    case EC_RES_SUCCESS:
      if (Length != 0) {
        CopyMem (Output, Packet + HEADER_SIZE, Length);
      }

      *OutputSize = Length;
      return EFI_SUCCESS;

    case EC_RES_INVALID_VERSION:
      return EFI_INCOMPATIBLE_VERSION;

    case EC_RES_UNAVAILABLE:
      return EFI_NOT_READY;

    case EC_RES_INVALID_COMMAND:
      return EFI_UNSUPPORTED;

    default:
      return EFI_DEVICE_ERROR;
  }
}

EFI_STATUS
EcCommandEx (UINT16 Command, UINT8 Version, CONST VOID *Input, UINTN InputSize,
             VOID *Output, UINTN *OutputSize)
{
  UINT8 *Packet;
  EFI_TPL OldTpl;
  EFI_STATUS Status;

  if ((OutputSize == NULL) || ((InputSize != 0) && (Input == NULL)) ||
      ((*OutputSize != 0) && (Output == NULL))) {
    return EFI_INVALID_PARAMETER;
  }

  // Protocol 3 uses little-endian 16-bit lengths. Each transport
  // enforces its own packet limit before initiating a transaction.
  if ((InputSize > MAX_UINT16) || (*OutputSize > MAX_UINT16)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  Packet = AllocateZeroPool (HEADER_SIZE + MAX (InputSize, *OutputSize));
  if (Packet == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  Packet[0] = 3;
  Packet[2] = (UINT8)Command;
  Packet[3] = (UINT8)(Command >> 8);
  Packet[4] = Version;
  Packet[6] = (UINT8)InputSize;
  Packet[7] = (UINT8)(InputSize >> 8);
  if (InputSize != 0) {
    CopyMem (Packet + HEADER_SIZE, Input, InputSize);
  }

  Packet[1] = CalculateCheckSum8 (Packet, HEADER_SIZE + InputSize);
  // Serialize the keyboard timer and other DXE consumers of this EC.
  OldTpl = gBS->RaiseTPL (TPL_NOTIFY);
  Status = EcExchange (Packet, HEADER_SIZE + InputSize, HEADER_SIZE + *OutputSize);
  gBS->RestoreTPL (OldTpl);
  if (!EFI_ERROR (Status)) {
    Status = DecodeResponse (Packet, Output, OutputSize);
  }

  FreePool (Packet);
  return Status;
}

EFI_STATUS
EcCommand (UINT16 Command, UINT8 Version, CONST VOID *Input, UINTN InputSize,
           VOID *Output, UINTN OutputSize)
{
  EFI_STATUS Status;
  UINTN Length = OutputSize;

  Status = EcCommandEx (Command, Version, Input, InputSize, Output, &Length);
  if (!EFI_ERROR (Status) && (Length != OutputSize)) {
    return EFI_BAD_BUFFER_SIZE;
  }

  return Status;
}
