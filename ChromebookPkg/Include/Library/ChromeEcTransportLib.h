// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Uefi.h>

// Exchange a protocol 3 packet in place. ResponseSize is the maximum
// wire length including the header. A short reply may have trailing pad bytes.
EFI_STATUS
EcExchange (UINT8 *Packet, UINTN RequestSize, UINTN ResponseSize);

// Return EFI_UNSUPPORTED if no interrupt line is available.
EFI_STATUS
EcInterruptPending (BOOLEAN *Pending);
