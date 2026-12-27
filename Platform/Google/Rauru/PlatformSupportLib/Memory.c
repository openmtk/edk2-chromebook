// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <PiPei.h>
#include <Guid/GraphicsInfoHob.h>
#include <Guid/FdtHob.h>
#include <Library/FdtLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/ArmLib.h>
#include <Library/ArmMmuLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/HobLib.h>
#include <Library/BlParseLib.h>
#include <Library/CorebootTableLib.h>
#include <Library/PlatformSupportLib.h>
#include <Library/PrintLib.h>
#include <Library/SerialPortLib.h>
#include <AArch64/AArch64.h>

#define WORK_BASE   FixedPcdGet64 (PcdPayloadWorkspaceBase)
#define WORK_END    (WORK_BASE + FixedPcdGet32 (PcdSystemMemoryUefiRegionSize))
#define FD_BASE     FixedPcdGet32 (PcdPayloadFdMemBase)
#define FD_SIZE     FixedPcdGet32 (PcdPayloadFdMemSize)
#define DTB_BASE    0xf0000000
#define RAM_FLAGS   (EFI_RESOURCE_ATTRIBUTE_PRESENT | EFI_RESOURCE_ATTRIBUTE_INITIALIZED | \
                     EFI_RESOURCE_ATTRIBUTE_TESTED | EFI_RESOURCE_ATTRIBUTE_WRITE_BACK_CACHEABLE)

STATIC
VOID
Fail (CHAR8 *Text)
{
  SerialPortWrite ((UINT8 *)Text, AsciiStrLen (Text));
  CpuDeadLoop ();
}

typedef struct {
  UINT64 Base;
  UINT64 End;
} RESERVED_RANGE;

typedef struct {
  RESERVED_RANGE               Reserved[128];
  UINTN                        Count;
  ARM_MEMORY_REGION_DESCRIPTOR Map[128];
  UINTN                        Used;
  BOOLEAN                      Workspace;
} MEMORY_CONTEXT;

// Round exclusions outwards. They can overlap or arrive in any order.
STATIC
VOID
Reserve (MEMORY_CONTEXT *Ctx, UINT64 Base, UINT64 Size)
{
  if (Size == 0) {
    return;
  }

  if ((Size > MAX_UINT64 - Base) || (Base + Size > MAX_UINT64 - EFI_PAGE_MASK) ||
      (Ctx->Count == ARRAY_SIZE (Ctx->Reserved))) {
    Fail ("Invalid memory reservation\r\n");
  }

  Ctx->Reserved[Ctx->Count++] = (RESERVED_RANGE){
    Base & ~EFI_PAGE_MASK, ALIGN_VALUE (Base + Size, EFI_PAGE_SIZE)
  };
}

STATIC
VOID
ReserveTreeMemory (MEMORY_CONTEXT *Ctx, CONST VOID *Tree)
{
  INTN Count;
  INTN Index;
  INT32 Parent;
  INT32 Node;
  INT32 Length;
  CONST UINT8 *Reg;
  CONST CHAR8 *Status;
  UINT64 Base;
  UINT64 Size;

  Count = FdtGetNumberOfReserveMapEntries (Tree);
  Parent = FdtPathOffset (Tree, "/reserved-memory");
  // Rauru uses two cells for addresses and sizes at both levels.
  if ((Count < 0) || (Parent < 0) || (FdtAddressCells (Tree, 0) != 2) ||
      (FdtSizeCells (Tree, 0) != 2) || (FdtAddressCells (Tree, Parent) != 2) ||
      (FdtSizeCells (Tree, Parent) != 2)) {
    Fail ("Invalid Rauru memory layout\r\n");
  }

  for (Index = 0; Index < Count; Index++) {
    if (FdtGetReserveMapEntry (Tree, Index, &Base, &Size) != 0) {
      Fail ("Invalid DT reservation\r\n");
    }

    Reserve (Ctx, Base, Size);
  }

  for (Node = FdtFirstSubnode (Tree, Parent); Node >= 0; Node = FdtNextSubnode (Tree, Node)) {
    Status = FdtGetProp (Tree, Node, "status", &Length);
    if ((Status != NULL) && (Length == sizeof ("disabled")) &&
        (CompareMem (Status, "disabled", sizeof ("disabled")) == 0)) {
      continue;
    }

    Reg = FdtGetProp (Tree, Node, "reg", &Length);
    if ((Reg == NULL) && (Length == -FDT_ERR_NOTFOUND)) {
      // A dynamic pool or IOVA-only reservation has no physical address.
      continue;
    }

    if ((Reg == NULL) || (Length <= 0) || ((Length % 16) != 0)) {
      Fail ("Invalid reserved-memory reg\r\n");
    }

    // FDT property data is only four-byte aligned.
    for (; Length > 0; Length -= 16, Reg += 16) {
      CopyMem (&Base, Reg, sizeof (Base));
      CopyMem (&Size, Reg + sizeof (Base), sizeof (Size));
      Reserve (Ctx, Fdt64ToCpu (Base), Fdt64ToCpu (Size));
    }
  }

  if (Node != -FDT_ERR_NOTFOUND) {
    Fail ("Invalid reserved-memory children\r\n");
  }
}

STATIC
RETURN_STATUS
ReportRam (MEMORY_MAP_ENTRY *Range, VOID *Context)
{
  MEMORY_CONTEXT *Ctx = Context;
  UINT64 Base = Range->Base;
  UINT64 End;
  UINT64 Next;
  UINTN Index;
  RESERVED_RANGE *Hole;

  if ((Range->Type != E820_RAM) || (Range->Size == 0)) {
    return RETURN_SUCCESS;
  }

  if (Range->Size > MAX_UINT64 - Base) {
    Fail ("Invalid RAM extent\r\n");
  }

  End = (Base + Range->Size) & ~EFI_PAGE_MASK;
  if (Base >= End) {
    return RETURN_SUCCESS;
  }

  Base = ALIGN_VALUE (Base, EFI_PAGE_SIZE);
  while (Base < End) {
    // Skip any reservation covering Base, or emit RAM up to the next one.
    Next = End;
    for (Index = 0; Index < Ctx->Count; Index++) {
      Hole = &Ctx->Reserved[Index];
      if (Hole->End <= Base) {
        continue;
      }

      if (Hole->Base <= Base) {
        Base = Hole->End;
        break;
      }

      Next = MIN (Next, Hole->Base);
    }

    if (Index != Ctx->Count) {
      continue;
    }

    if (Ctx->Used + 3 >= ARRAY_SIZE (Ctx->Map)) {
      Fail ("Too many RAM extents\r\n");
    }

    if ((Base <= WORK_BASE) && (Next >= WORK_END)) {
      Ctx->Workspace = TRUE;
    }

    Ctx->Map[Ctx->Used++] = (ARM_MEMORY_REGION_DESCRIPTOR){
      Base, Base, Next - Base, ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK
    };
    BuildResourceDescriptorHob (EFI_RESOURCE_SYSTEM_MEMORY, RAM_FLAGS, Base, Next - Base);
    Base = Next;
  }

  return RETURN_SUCCESS;
}

STATIC
EFI_STATUS
PublishTree (VOID *Tree, CONST MEMORY_CONTEXT *Ctx)
{
  UINT64 Reg[ARRAY_SIZE (Ctx->Map)][2];
  UINT64 Address = (UINTN)Tree;
  UINTN Index;
  INT32 Node;

  // Use exactly the RAM extents that were reported to DXE.
  for (Index = 0; Index < Ctx->Used; Index++) {
    Reg[Index][0] = CpuToFdt64 (Ctx->Map[Index].PhysicalBase);
    Reg[Index][1] = CpuToFdt64 (Ctx->Map[Index].Length);
  }

  while ((Node = FdtNodeOffsetByPropValue (Tree, -1, "device_type", "memory", sizeof ("memory"))) >= 0) {
    if (FdtDelNode (Tree, Node) != 0) {
      return EFI_COMPROMISED_DATA;
    }
  }

  if (Node != -FDT_ERR_NOTFOUND) {
    return EFI_COMPROMISED_DATA;
  }

  Node = FdtAddSubnode (Tree, 0, "memory");
  if ((Node < 0) || (FdtSetProp (Tree, Node, "device_type", "memory", sizeof ("memory")) != 0) ||
      (FdtSetProp (Tree, Node, "reg", Reg, Ctx->Used * sizeof (Reg[0])) != 0)) {
    return EFI_DEVICE_ERROR;
  }

  return BuildGuidDataHob (&gFdtHobGuid, &Address, sizeof (Address)) == NULL ?
         EFI_OUT_OF_RESOURCES : EFI_SUCCESS;
}

STATIC
CONST VOID *
SelectDeviceTree (VOID)
{
  CONST struct cb_board_config *Board;
  CONST FDT_HEADER *Tree;
  UINTN Address;
  UINTN Size;
  CHAR8 Compatible[sizeof ("google,navi-sku4294967295")];

  Board = CorebootRecord (CB_TAG_BOARD_CONFIG);
  if ((Board == NULL) || (Board->size < OFFSET_OF (struct cb_board_config, fw_config_override_mask)) ||
      (Board->sku_id == MAX_UINT32)) {
    Fail ("Missing coreboot SKU ID\r\n");
  }

  AsciiSPrint (Compatible, sizeof (Compatible), "google,navi-sku%Lu", (UINT64)Board->sku_id);
  SerialPortWrite ((UINT8 *)Compatible, AsciiStrLen (Compatible));
  SerialPortWrite ((UINT8 *)"\r\n", 2);

  // The ELF segment contains 8-byte aligned DTBs followed by a zero word.
  Address = DTB_BASE;
  while (Address <= FD_BASE - sizeof (FDT_HEADER)) {
    Tree = (CONST FDT_HEADER *)Address;
    if (Tree->Magic == 0) {
      break;
    }

    Size = FdtTotalSize (Tree);
    if ((Size < sizeof (*Tree)) || (Size > SIZE_1MB) || (Size > FD_BASE - Address) ||
        (FdtCheckHeader (Tree) != 0)) {
      Fail ("Invalid Navi DTB\r\n");
    }

    if (FdtNodeCheckCompatible (Tree, 0, Compatible) == 0) {
      return Tree;
    }

    Address += ALIGN_VALUE (Size, 8);
  }

  Fail ("No matching Navi DTB\r\n");
  return NULL;
}

EFI_STATUS EFIAPI
ParsePlatformInfo (VOID)
{
  MEMORY_CONTEXT Ctx = { 0 };
  ARM_MEMORY_REGION_DESCRIPTOR FbMap = { 0 };
  CONST VOID *Source;
  VOID *Tree;
  UINTN TreeSize;
  EFI_STATUS Status;
  struct cb_framebuffer *Fb;
  EFI_PEI_GRAPHICS_INFO_HOB Info = { 0 };
  UINT64 Base;
  UINT64 Size;

  SerialPortWrite ((UINT8 *)"Navi SEC\r\n", 10);
  Status = SaveCorebootTable (GetParameterBase ());
  if (EFI_ERROR (Status)) {
    return Status;
  }

  Source = SelectDeviceTree ();
  ReserveTreeMemory (&Ctx, Source);
  Reserve (&Ctx, 0, SIZE_1GB);
  Reserve (&Ctx, FD_BASE, FD_SIZE);

  // Relocate the tree into the payload workspace before making the
  // original ELF segment available to DXE. Leave room for DXE edits.
  TreeSize = FdtTotalSize (Source) + 2 * EFI_PAGE_SIZE;
  Tree = AllocatePages (EFI_SIZE_TO_PAGES (TreeSize));
  if ((Tree == NULL) || (FdtOpenInto (Source, Tree, TreeSize) != 0)) {
    Fail ("Cannot relocate Navi DTB\r\n");
  }

  Fb = CorebootRecord (CB_TAG_FRAMEBUFFER);
  if ((Fb != NULL) && !RETURN_ERROR (ParseGfxInfo (&Info)) &&
      (Fb->bits_per_pixel == 32) && ((Fb->bytes_per_line & 3) == 0) &&
      (Fb->red_mask_size == 8) && (Fb->green_mask_size == 8) && (Fb->blue_mask_size == 8) &&
      (Info.GraphicsMode.PixelFormat < PixelBitMask)) {
    Base = Info.FrameBufferBase;
    Size = Info.FrameBufferSize;
    if ((Base < SIZE_1GB) || (Size == 0) || (Size > SIZE_128MB) || (Base > SIZE_4GB - Size) ||
        ((Base < FD_BASE + FD_SIZE) && (Base + Size > WORK_BASE))) {
      return EFI_COMPROMISED_DATA;
    }

    FbMap.PhysicalBase = Base & ~EFI_PAGE_MASK;
    FbMap.VirtualBase = FbMap.PhysicalBase;
    FbMap.Length = ALIGN_VALUE (Base + Size, EFI_PAGE_SIZE) - FbMap.PhysicalBase;
    FbMap.Attributes = ARM_MEMORY_REGION_ATTRIBUTE_UNCACHED_UNBUFFERED;
    Reserve (&Ctx, Base, Size);
    BuildGuidDataHob (&gEfiGraphicsInfoHobGuid, &Info, sizeof (Info));
  }

  if (RETURN_ERROR (ParseMemoryInfo (ReportRam, &Ctx)) || !Ctx.Workspace) {
    Fail ("Missing coreboot workspace RAM\r\n");
  }

  Ctx.Map[Ctx.Used] = (ARM_MEMORY_REGION_DESCRIPTOR){ 0, 0, SIZE_1GB, ARM_MEMORY_REGION_ATTRIBUTE_DEVICE };
  Ctx.Map[Ctx.Used + 1] = (ARM_MEMORY_REGION_DESCRIPTOR){ FD_BASE, FD_BASE, FD_SIZE, ARM_MEMORY_REGION_ATTRIBUTE_WRITE_BACK };
  Ctx.Map[Ctx.Used + 2] = FbMap;
  BuildResourceDescriptorHob (EFI_RESOURCE_FIRMWARE_DEVICE, RAM_FLAGS, FD_BASE, FD_SIZE);
  if (ArmReadCurrentEL () == AARCH64_EL2) {
    ArmWriteHcr (ArmReadHcr () | ARM_HCR_TGE);
  }

  Status = ArmConfigureMmu (Ctx.Map, NULL, NULL);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  return PublishTree (Tree, &Ctx);
}
