// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <PiDxe.h>
#include <Guid/CbCorebootTableHob.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/HobLib.h>
#include <Library/CorebootTableLib.h>

EFI_STATUS
SaveCorebootTable (CONST struct cb_header *Header)
{
  CB_COREBOOT_TABLE_HOB Table = { 0 };
  VOID *Buffer;

  if (Header == NULL) {
    return EFI_NOT_FOUND;
  }

  if (Header->table_bytes > MAX_UINT32 - sizeof (*Header)) {
    return EFI_COMPROMISED_DATA;
  }

  // Preserve the records across changes to the firmware address map.
  Table.Size = sizeof (*Header) + Header->table_bytes;
  Buffer = AllocatePages (EFI_SIZE_TO_PAGES (Table.Size));
  if (Buffer == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  CopyMem (Buffer, Header, Table.Size);
  Table.Address = (UINTN)Buffer;
  if (BuildGuidDataHob (&gUefiPayloadCbTableHobGuid, &Table, sizeof (Table)) == NULL) {
    return EFI_OUT_OF_RESOURCES;
  }

  return EFI_SUCCESS;
}

VOID *
CorebootRecord (UINT32 Tag)
{
  VOID *Hob;
  CB_COREBOOT_TABLE_HOB *Table;

  Hob = GetFirstGuidHob (&gUefiPayloadCbTableHobGuid);
  if ((Hob == NULL) || (GET_GUID_HOB_DATA_SIZE (Hob) < sizeof (*Table))) {
    return NULL;
  }

  Table = GET_GUID_HOB_DATA (Hob);
  return CbFindRecord ((VOID *)(UINTN)Table->Address, Table->Size, Tag);
}

CONST struct cb_gpio *
CorebootGpio (CONST CHAR8 *Name)
{
  struct cb_gpios *Pins;
  UINTN Index;

  Pins = CorebootRecord (CB_TAG_GPIO);
  if ((Pins == NULL) || (Pins->size < sizeof (*Pins)) ||
      (Pins->count > (Pins->size - sizeof (*Pins)) / sizeof (*Pins->gpios))) {
    return NULL;
  }

  for (Index = 0; Index < Pins->count; Index++) {
    if (AsciiStrnCmp (Name, Pins->gpios[Index].name, sizeof (Pins->gpios[Index].name)) == 0) {
      return &Pins->gpios[Index];
    }
  }

  return NULL;
}
