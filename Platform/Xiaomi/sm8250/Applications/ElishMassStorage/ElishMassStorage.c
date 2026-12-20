/** @file
  Launch the bundled Linux EFI image with elish storage boot data.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <Pi/PiFirmwareFile.h>
#include <Guid/Fdt.h>
#include <Guid/LinuxEfiInitrdMedia.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DevicePathLib.h>
#include <Library/DxeServicesLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>
#include <Protocol/LoadedImage.h>
#include <Protocol/LoadFile2.h>

STATIC CONST EFI_GUID mBootDataGuid = {
  0x1b072a33, 0x6e76, 0x481d, { 0xad, 0x82, 0x87, 0x45, 0x21, 0xb7, 0xf5, 0x3c }
};

STATIC VOID  *mInitrd;
STATIC UINTN mInitrdSize;

#pragma pack (1)
STATIC struct {
  VENDOR_DEVICE_PATH       Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} mInitrdPath = {
  {
    { MEDIA_DEVICE_PATH, MEDIA_VENDOR_DP, { sizeof (VENDOR_DEVICE_PATH), 0 } },
    LINUX_EFI_INITRD_MEDIA_GUID
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { END_DEVICE_PATH_LENGTH, 0 } }
};
#pragma pack ()

STATIC
EFI_STATUS
EFIAPI
LoadInitrd (
  IN EFI_LOAD_FILE2_PROTOCOL  *This,
  IN EFI_DEVICE_PATH_PROTOCOL *FilePath,
  IN BOOLEAN                  BootPolicy,
  IN OUT UINTN                *BufferSize,
  OUT VOID                    *Buffer OPTIONAL
  )
{
  if ((FilePath == NULL) || !IsDevicePathEnd (FilePath) || (BufferSize == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (BootPolicy) {
    return EFI_UNSUPPORTED;
  }

  if ((Buffer == NULL) || (*BufferSize < mInitrdSize)) {
    *BufferSize = mInitrdSize;
    return EFI_BUFFER_TOO_SMALL;
  }

  CopyMem (Buffer, mInitrd, mInitrdSize);
  *BufferSize = mInitrdSize;
  return EFI_SUCCESS;
}

STATIC EFI_LOAD_FILE2_PROTOCOL mLoadInitrd = { LoadInitrd };

EFI_STATUS
EFIAPI
ElishMassStorageEntry (
  IN EFI_HANDLE       ImageHandle,
  IN EFI_SYSTEM_TABLE *SystemTable
  )
{
  STATIC CHAR16 Options[] = L"console=tty0 efi=novamap pd_ignore_unused clk_ignore_unused rdinit=/init panic=0";
  EFI_STATUS                Status;
  EFI_STATUS                RestoreStatus;
  EFI_HANDLE                KernelImage;
  EFI_HANDLE                InitrdHandle;
  EFI_LOADED_IMAGE_PROTOCOL *LoadedKernel;
  VOID                      *PreviousDtb;
  VOID                      *Dtb;
  VOID                      *Kernel;
  UINTN                     DtbSize;
  UINTN                     KernelSize;
  BOOLEAN                   DtbInstalled;

  KernelImage = NULL;
  InitrdHandle = NULL;
  PreviousDtb = NULL;
  Dtb         = NULL;
  Kernel      = NULL;
  DtbInstalled = FALSE;

  Status = GetSectionFromFv (&mBootDataGuid, EFI_SECTION_RAW, 0, &Dtb, &DtbSize);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  if ((DtbSize < 40) || (SwapBytes32 (ReadUnaligned32 (Dtb)) != 0xd00dfeed) ||
      (SwapBytes32 (ReadUnaligned32 ((UINT32 *)Dtb + 1)) != DtbSize)) {
    Status = EFI_COMPROMISED_DATA;
    goto Done;
  }

  Status = GetSectionFromFv (&mBootDataGuid, EFI_SECTION_RAW, 1, &mInitrd, &mInitrdSize);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = GetSectionFromFv (&mBootDataGuid, EFI_SECTION_RAW, 2, &Kernel, &KernelSize);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  Status = gBS->LoadImage (FALSE, ImageHandle, NULL, Kernel, KernelSize, &KernelImage);
  FreePool (Kernel);
  if (EFI_ERROR (Status)) {
    KernelImage = NULL;
    goto Done;
  }

  Status = gBS->HandleProtocol (KernelImage, &gEfiLoadedImageProtocolGuid, (VOID **)&LoadedKernel);
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  // Scope the mainline DTB and RAM disk to this application.
  EfiGetSystemConfigurationTable (&gFdtTableGuid, &PreviousDtb);
  Status = gBS->InstallConfigurationTable (&gFdtTableGuid, Dtb);
  if (EFI_ERROR (Status)) {
    goto Done;
  }
  DtbInstalled = TRUE;

  Status = gBS->InstallMultipleProtocolInterfaces (
                  &InitrdHandle,
                  &gEfiDevicePathProtocolGuid, &mInitrdPath,
                  &gEfiLoadFile2ProtocolGuid, &mLoadInitrd,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    goto Done;
  }

  LoadedKernel->LoadOptions = Options;
  LoadedKernel->LoadOptionsSize = sizeof (Options);
  Print (L"elish Mass Storage: starting Linux with the elish DTB and external initramfs\n");
  Status = gBS->StartImage (KernelImage, NULL, NULL);
  // The image core unloads an EFI application when StartImage returns.
  KernelImage = NULL;

Done:
  if (InitrdHandle != NULL) {
    gBS->UninstallMultipleProtocolInterfaces (
           InitrdHandle,
           &gEfiLoadFile2ProtocolGuid, &mLoadInitrd,
           &gEfiDevicePathProtocolGuid, &mInitrdPath,
           NULL
           );
  }
  if (DtbInstalled) {
    RestoreStatus = gBS->InstallConfigurationTable (&gFdtTableGuid, PreviousDtb);
    if (EFI_ERROR (RestoreStatus)) {
      Print (L"Mass Storage: could not restore the previous DTB (%r)\n", RestoreStatus);
      Dtb = NULL;
    }
  }
  if (KernelImage != NULL) {
    gBS->UnloadImage (KernelImage);
  }
  if (mInitrd != NULL) {
    FreePool (mInitrd);
    mInitrd = NULL;
    mInitrdSize = 0;
  }
  if (Dtb != NULL) {
    FreePool (Dtb);
  }
  if (EFI_ERROR (Status)) {
    Print (L"Mass Storage launch failed: %r\n", Status);
  }
  return Status;
}
