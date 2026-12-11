// SPDX-License-Identifier: BSD-2-Clause-Patent

#include <Uefi.h>
#include <IndustryStandard/Bmp.h>
#include <Library/BaseLib.h>
#include <Library/BmpSupportLib.h>
#include <Library/DebugLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Protocol/AcpiSystemDescriptionTable.h>

#include "LcdBootLogo.h"

STATIC
EFI_ACPI_6_5_BOOT_GRAPHICS_RESOURCE_TABLE *
FindBootGraphicsTable (
  VOID
  )
{
  EFI_ACPI_SDT_PROTOCOL   *Sdt;
  EFI_ACPI_SDT_HEADER     *Header;
  EFI_ACPI_TABLE_VERSION  Version;
  UINTN                   Key;
  UINTN                   Index;

  if (EFI_ERROR (gBS->LocateProtocol (&gEfiAcpiSdtProtocolGuid, NULL, (VOID **)&Sdt))) {
    return NULL;
  }

  for (Index = 0; !EFI_ERROR (Sdt->GetAcpiTable (Index, &Header, &Version, &Key)); Index++) {
    if ((Header->Signature == EFI_ACPI_6_5_BOOT_GRAPHICS_RESOURCE_TABLE_SIGNATURE) &&
        (Header->Length == sizeof (EFI_ACPI_6_5_BOOT_GRAPHICS_RESOURCE_TABLE)))
    {
      return (VOID *)Header;
    }
  }

  return NULL;
}

STATIC
VOID
RotateBitmap (
  IN  CONST EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *Source,
  OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL        *Target,
  IN  UINTN                                Width,
  IN  UINTN                                Height,
  IN  UINT16                               Rotation
  )
{
  UINTN  X;
  UINTN  Y;
  UINTN  Index;

  // Use the same logical-to-native mapping as LcdGraphicsBltRotated.
  for (Y = 0; Y < Height; Y++) {
    for (X = 0; X < Width; X++) {
      Index = (Rotation == 270) ? (Width - X - 1) * Height + Y :
                                  X * Height + (Height - Y - 1);
      Target[Index] = Source[Y * Width + X];
    }
  }
}

VOID
LcdDrawNativeBootLogo (
  IN  EFI_GRAPHICS_OUTPUT_PROTOCOL  *Gop,
  IN  UINT16                        Rotation,
  IN  UINT8                         Scale,
  OUT LCD_BOOT_LOGO                  *Logo
  )
{
  EFI_ACPI_6_5_BOOT_GRAPHICS_RESOURCE_TABLE  *Table;
  BMP_IMAGE_HEADER                          *Bmp;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL             *Source;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL             *Target;
  VOID                                      *Bitmap;
  UINT32                                    BitmapSize;
  UINTN                                     BltSize;
  UINTN                                     Width;
  UINTN                                     Height;
  UINTN                                     NativeWidth;
  UINTN                                     NativeHeight;
  UINTN                                     NativeX;
  UINTN                                     NativeY;
  UINTN                                     OffsetX;
  UINTN                                     OffsetY;
  EFI_GRAPHICS_OUTPUT_BLT_PIXEL             *Scaled;
  UINTN                                     X;
  UINTN                                     Y;
  EFI_STATUS                                Status;

  Logo->Bitmap = NULL;
  Table = FindBootGraphicsTable ();
  if ((Table == NULL) || (Table->Version != EFI_ACPI_6_5_BGRT_VERSION) ||
      (Table->ImageType != EFI_ACPI_6_5_BGRT_IMAGE_TYPE_BMP) ||
      (Table->Status != EFI_ACPI_6_5_BGRT_STATUS_DISPLAYED) ||
      (Table->ImageAddress == 0))
  {
    return;
  }

  NativeWidth  = Gop->Mode->Info->HorizontalResolution;
  NativeHeight = Gop->Mode->Info->VerticalResolution;
  Bmp = (BMP_IMAGE_HEADER *)(UINTN)Table->ImageAddress;

  // ReadyToBoot registered a bitmap in the landscape GOP's coordinates, and
  // with "Firmware Text Size" = Large that GOP was Scale times smaller: the
  // logo was on screen Scale times bigger.  It is drawn that big here too,
  // so it stays where it was when the OS takes over.  Bound the rectangle
  // against the native geometry before allocating or drawing.
  if (Scale == 0) {
    Scale = 1;
  }

  OffsetX = (UINTN)Table->ImageOffsetX * Scale;
  OffsetY = (UINTN)Table->ImageOffsetY * Scale;
  if ((OffsetX >= NativeHeight) || (OffsetY >= NativeWidth) ||
      ((UINTN)Bmp->PixelWidth * Scale > NativeHeight - OffsetX) ||
      ((UINTN)Bmp->PixelHeight * Scale > NativeWidth - OffsetY) ||
      (Bmp->Size > sizeof (*Bmp) + Gop->Mode->FrameBufferSize))
  {
    return;
  }

  Source = NULL;
  BltSize = 0;
  Status = TranslateBmpToGopBlt (Bmp, Bmp->Size, &Source, &BltSize, &Height, &Width);
  if (EFI_ERROR (Status)) {
    return;
  }

  if (Scale > 1) {
    Scaled = AllocatePool (BltSize * Scale * Scale);
    if (Scaled == NULL) {
      FreePool (Source);
      return;
    }

    for (Y = 0; Y < Height * Scale; Y++) {
      for (X = 0; X < Width * Scale; X++) {
        Scaled[Y * Width * Scale + X] = Source[(Y / Scale) * Width + (X / Scale)];
      }
    }

    FreePool (Source);
    Source   = Scaled;
    Width   *= Scale;
    Height  *= Scale;
    BltSize *= (UINTN)Scale * Scale;
  }

  Target = AllocatePool (BltSize);
  if (Target == NULL) {
    FreePool (Source);
    return;
  }

  RotateBitmap (Source, Target, Width, Height, Rotation);
  FreePool (Source);
  if (Rotation == 270) {
    NativeX = OffsetY;
    NativeY = NativeHeight - OffsetX - Width;
  } else {
    NativeX = NativeWidth - OffsetY - Height;
    NativeY = OffsetX;
  }

  Bitmap = NULL;
  BitmapSize = 0;
  Status = TranslateGopBltToBmp (Target, (UINT32)Width, (UINT32)Height, &Bitmap, &BitmapSize);
  if (!EFI_ERROR (Status)) {
    Status = Gop->Blt (Gop, Target, EfiBltBufferToVideo, 0, 0, NativeX, NativeY, Height, Width, 0);
  }

  FreePool (Target);
  if (EFI_ERROR (Status)) {
    if (Bitmap != NULL) {
      FreePool (Bitmap);
    }

    return;
  }

  Logo->Original = *Table;
  Logo->Bitmap = Bitmap;
  Table->ImageAddress = (UINTN)Bitmap;
  Table->ImageOffsetX = (UINT32)NativeX;
  Table->ImageOffsetY = (UINT32)NativeY;
  // ACPI BGRT status bits 2:1 give the orientation offset in 90 degree
  // steps.  Windows turns the text it draws at boot (the disk check line)
  // by it, and with our own rotation in there that text was upside down on
  // the Vita (panel rotation 270): Windows counts the other way round.
  Table->Status |= (UINT8)((((360 - Rotation) % 360) / 90) << 1);
  Table->Header.Checksum = 0;
  Table->Header.Checksum = CalculateCheckSum8 ((UINT8 *)Table, sizeof (*Table));
  DEBUG ((DEBUG_INFO, "GOP: boot logo rotated %u degrees in native framebuffer\n", Rotation));
}

VOID
LcdRestoreBootLogo (
  IN OUT LCD_BOOT_LOGO  *Logo
  )
{
  EFI_ACPI_6_5_BOOT_GRAPHICS_RESOURCE_TABLE  *Table;

  if (Logo->Bitmap == NULL) {
    return;
  }

  Table = FindBootGraphicsTable ();
  if ((Table != NULL) && (Table->ImageAddress == (UINTN)Logo->Bitmap)) {
    *Table = Logo->Original;
  }

  FreePool (Logo->Bitmap);
  Logo->Bitmap = NULL;
}
