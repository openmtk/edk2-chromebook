// SPDX-License-Identifier: BSD-2-Clause-Patent
#include <Uefi.h>
#include <Protocol/UfsHostControllerPlatform.h>
#include <Guid/Fdt.h>
#include <Guid/FdtHob.h>
#include <Guid/GraphicsInfoHob.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>
#include <Library/NonDiscoverableDeviceRegistrationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/CorebootTableLib.h>

STATIC
BOOLEAN
AssertGpio (CONST CHAR8 *Name)
{
  CONST struct cb_gpio *Pin = CorebootGpio (Name);

  if ((Pin == NULL) || (Pin->port >= 271)) {
    return FALSE;
  }

  // MT8196 DOUT SET and RESET aliases. Coreboot sets direction and mux.
  MmioWrite32 (0x1002d100 + (Pin->port / 32) * 16 + (Pin->polarity ? 4 : 8),
               1U << (Pin->port % 32));
  return TRUE;
}

STATIC
VOID
StartPipe (UINTN Overlay, UINTN Blender, UINT32 Address)
{
  // Coreboot configured the pixel format, timing and pitch.
  MmioWrite32 (Overlay + 0xf40, Address);
  MmioOr32 (Overlay + 0x20, BIT0);
  MmioOr32 (Overlay + 0x100, BIT0);
  MmioOr32 (Overlay + 0x40, BIT0);
  MmioOr32 (Blender + 0x40, BIT0);
}

STATIC EFI_STATUS EFIAPI
UsbPower (NON_DISCOVERABLE_DEVICE *Device)
{
  if (AssertGpio ("XHCI init done")) {
    gBS->Stall (500000);
  }

  return EFI_SUCCESS;
}

STATIC EFI_STATUS EFIAPI
UfsCallback (EFI_HANDLE Controller, EDKII_UFS_HC_PLATFORM_CALLBACK_PHASE Phase, VOID *Data)
{
  EDKII_UFS_HC_DRIVER_INTERFACE *Host = Data;
  // MT8196 requires DME_SET(PA_LOCAL_TX_LCC_ENABLE, 0) before link startup.
  EDKII_UIC_COMMAND DisableLcc = { 0x02, 0x155e0000, 0, 0 };

  if (Phase != EdkiiUfsHcPreLinkStartup) {
    return EFI_SUCCESS;
  }

  return Host->UfsExecUicCommand (Host, &DisableLcc);
}

STATIC EDKII_UFS_HC_PLATFORM_PROTOCOL mUfs = {
  EDKII_UFS_HC_PLATFORM_PROTOCOL_VERSION, NULL, UfsCallback,
  EdkiiUfsCardRefClkFreqObsolete, FALSE, FALSE
};

// Phandles and node offsets are specific to the selected DTB. Resolve
// offsets again after edits that can move another node.
STATIC
INT32
EnsurePhandle (VOID *Tree, INT32 Node, UINT32 *Handle)
{
  *Handle = FdtGetPhandle (Tree, Node);
  if (*Handle != 0) {
    return 0;
  }

  if ((FdtFindMaxPhandle (Tree, Handle) != 0) || (*Handle >= MAX_UINT32 - 1)) {
    return -FDT_ERR_BADPHANDLE;
  }

  (*Handle)++;
  return FdtSetPropU32 (Tree, Node, "phandle", *Handle);
}

STATIC
EFI_STATUS
ReserveDisplay (VOID *Tree, EFI_PEI_GRAPHICS_INFO_HOB *Info, BOOLEAN Dual)
{
  STATIC CONST CHAR8 *CONST Pipes[] = {
    "/soc/dma-controller@32850000", "/soc/dma-controller@32c50000"
  };
  UINT64 Reg[2];
  UINT32 Mapping[5];
  UINT32 Region;
  UINT32 Device;
  UINTN Index;
  INT32 Node;
  INT32 Dma;

  Node = FdtPathOffset (Tree, "/reserved-memory");
  if (Node < 0) {
    return EFI_NOT_FOUND;
  }

  Node = FdtAddSubnode (Tree, Node, "bootlogo");
  Reg[0] = CpuToFdt64 (Info->FrameBufferBase);
  Reg[1] = CpuToFdt64 (Info->FrameBufferSize);
  if ((Node < 0) || (FdtSetProp (Tree, Node, "reg", Reg, sizeof (Reg)) != 0) ||
      (FdtSetPropEmpty (Tree, Node, "no-map") != 0) ||
      (EnsurePhandle (Tree, Node, &Region) != 0)) {
    return EFI_DEVICE_ERROR;
  }

  // Preserve each active EXDMA controller's identity mapping when the
  // OS attaches its IOMMU. Both pipes read from the same framebuffer.
  Region = CpuToFdt32 (Region);
  CopyMem (&Mapping[1], Reg, sizeof (Reg));
  for (Index = 0; Index < (Dual ? 2U : 1U); Index++) {
    Dma = FdtPathOffset (Tree, Pipes[Index]);
    if (Dma == -FDT_ERR_NOTFOUND) {
      // Some device trees omit the display DMA nodes.
      continue;
    }

    if ((Dma < 0) || (EnsurePhandle (Tree, Dma, &Device) != 0) ||
        (FdtAppendProp (Tree, Dma, "memory-region", &Region, sizeof (Region)) != 0)) {
      return EFI_DEVICE_ERROR;
    }

    Mapping[0] = CpuToFdt32 (Device);
    Node = FdtPathOffset (Tree, "/reserved-memory/bootlogo");
    if ((Node < 0) || (FdtAppendProp (Tree, Node, "iommu-addresses", Mapping, sizeof (Mapping)) != 0)) {
      return EFI_DEVICE_ERROR;
    }
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
InstallTree (EFI_PEI_GRAPHICS_INFO_HOB *Info, BOOLEAN Dual)
{
  VOID *Hob;
  VOID *Tree;
  EFI_STATUS Status;

  Hob = GetFirstGuidHob (&gFdtHobGuid);
  if ((Hob == NULL) || (GET_GUID_HOB_DATA_SIZE (Hob) != sizeof (UINT64))) {
    return EFI_NOT_FOUND;
  }

  Tree = (VOID *)(UINTN)*(UINT64 *)GET_GUID_HOB_DATA (Hob);
  if (Info != NULL) {
    Status = ReserveDisplay (Tree, Info, Dual);
    if (EFI_ERROR (Status)) {
      DEBUG ((DEBUG_WARN, "Navi: framebuffer reservation failed: %r\n", Status));
    }
  }

  DEBUG ((DEBUG_INFO, "Navi FDT at 0x%lx, size 0x%x\n", (UINT64)(UINTN)Tree, FdtTotalSize (Tree)));
  return gBS->InstallConfigurationTable (&gFdtTableGuid, Tree);
}

EFI_STATUS EFIAPI
NaviInit (EFI_HANDLE Image, EFI_SYSTEM_TABLE *SystemTable)
{
  EFI_STATUS Status;
  BOOLEAN Dual = FALSE;
  VOID *Hob;
  EFI_PEI_GRAPHICS_INFO_HOB *Info = NULL;
  struct cb_framebuffer *Fb;

  Hob = GetFirstGuidHob (&gEfiGraphicsInfoHobGuid);
  if (Hob != NULL) {
    Info = GET_GUID_HOB_DATA (Hob);
    Fb = CorebootRecord (CB_TAG_FRAMEBUFFER);
    StartPipe (0x32850000, 0x328e0000, Info->FrameBufferBase);
    if ((Fb != NULL) && (Fb->size > OFFSET_OF (struct cb_framebuffer, flags)) &&
        (Fb->flags & CB_FRAMEBUFFER_DUAL_PIPE)) {
      Dual = TRUE;
      StartPipe (0x32c50000, 0x32ce0000, Info->FrameBufferBase + Info->GraphicsMode.HorizontalResolution * 2);
    }

    AssertGpio ("PWM control");
    AssertGpio ("backlight enable");
  }

  Status = InstallTree (Info, Dual);
  DEBUG ((DEBUG_INFO, "Navi DTB: %r\n", Status));
  Status = gBS->InstallProtocolInterface (&Image, &gEdkiiUfsHcPlatformProtocolGuid, EFI_NATIVE_INTERFACE, &mUfs);
  if (!EFI_ERROR (Status)) {
    Status = RegisterNonDiscoverableMmioDevice (
               NonDiscoverableDeviceTypeUfs, NonDiscoverableDeviceDmaTypeNonCoherent,
               NULL, NULL, 1, (UINTN)0x16810000, (UINTN)SIZE_64KB
               );
  }

  DEBUG ((DEBUG_INFO, "Navi UFS: %r\n", Status));
  Status = RegisterNonDiscoverableMmioDevice (
             NonDiscoverableDeviceTypeXhci, NonDiscoverableDeviceDmaTypeNonCoherent,
             UsbPower, NULL, 1, (UINTN)0x16700000, (UINTN)SIZE_64KB
             );
  DEBUG ((DEBUG_INFO, "Navi xHCI: %r\n", Status));
  // The UFS protocol and FDT may be live even if a host registration failed.
  return EFI_SUCCESS;
}
