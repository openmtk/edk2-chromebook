// SPDX-License-Identifier: BSD-2-Clause-Patent
#pragma once
#include <Uefi.h>
#include <Coreboot.h>

// Call in SEC with the validated table returned by CbParseLib.
// Referenced objects outside the table remain owned by coreboot.
EFI_STATUS
SaveCorebootTable (CONST struct cb_header *Header);

VOID *
CorebootRecord (UINT32 Tag);

CONST struct cb_gpio *
CorebootGpio (CONST CHAR8 *Name);
