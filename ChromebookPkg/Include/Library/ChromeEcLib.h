// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Uefi.h>

#define EC_CMD_GET_NEXT_EVENT      0x67
#define EC_CMD_HOST_EVENT_GET_B    0x87
#define EC_CMD_HOST_EVENT_CLEAR_B  0x8f

// On input OutputSize is the buffer capacity. On success it is the number
// of bytes returned. A version mismatch returns EFI_INCOMPATIBLE_VERSION.
// An empty EC event queue returns EFI_NOT_READY. Call at TPL_CALLBACK or lower.
EFI_STATUS
EcCommandEx (UINT16 Command, UINT8 Version, CONST VOID *Input, UINTN InputSize,
             VOID *Output, UINTN *OutputSize);

// Fixed-length protocol 3 commands. Call at TPL_CALLBACK or lower.
EFI_STATUS
EcCommand (UINT16 Command, UINT8 Version, CONST VOID *Input, UINTN InputSize,
           VOID *Output, UINTN OutputSize);
