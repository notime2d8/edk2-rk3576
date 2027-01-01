/** @file

  Copyright (c) 2025, Mario Bălănică <mariobalanica02@gmail.com>

  SPDX-License-Identifier: BSD-2-Clause-Patent

**/

#include <Library/BaseMemoryLib.h>

#include "LcdGraphicsOutputDxe.h"

STATIC
EFI_STATUS
LcdGraphicsBltCheckParameters (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BltBuffer  OPTIONAL,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta       OPTIONAL
  )
{
  UINT32  HorizontalResolution = This->Mode->Info->HorizontalResolution;
  UINT32  VerticalResolution   = This->Mode->Info->VerticalResolution;

  if ((Width == 0) || (Height == 0)) {
    return EFI_INVALID_PARAMETER;
  }

  if ((BltBuffer == NULL) &&
      ((BltOperation == EfiBltVideoFill) ||
       (BltOperation == EfiBltBufferToVideo) ||
       (BltOperation == EfiBltVideoToBltBuffer)))
  {
    ASSERT (FALSE);
    return EFI_INVALID_PARAMETER;
  }

  //
  // If we are reading data out of the video buffer,
  // check that the source area is within the display limits.
  //
  if ((BltOperation == EfiBltVideoToBltBuffer) ||
      (BltOperation == EfiBltVideoToVideo))
  {
    if ((Height > VerticalResolution) || (SourceY > VerticalResolution - Height) ||
        (Width > HorizontalResolution) || (SourceX > HorizontalResolution - Width))
    {
      return EFI_INVALID_PARAMETER;
    }
  }

  //
  // If we are writing data into the video buffer,
  // check that the destination area is within the display limits.
  //
  if ((BltOperation == EfiBltVideoFill) ||
      (BltOperation == EfiBltBufferToVideo) ||
      (BltOperation == EfiBltVideoToVideo))
  {
    if ((Height > VerticalResolution) || (DestinationY > VerticalResolution - Height) ||
        (Width > HorizontalResolution) || (DestinationX > HorizontalResolution - Width))
    {
      return EFI_INVALID_PARAMETER;
    }
  }

  return EFI_SUCCESS;
}

EFI_STATUS
EFIAPI
LcdGraphicsBlt (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BltBuffer  OPTIONAL,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta       OPTIONAL
  )
{
  EFI_STATUS  Status;
  UINT32      *FrameBuffer;
  UINT32      HorizontalResolution;
  UINTN       WidthInBytes;
  UINT32      *SourceBuffer;
  UINT32      *DestinationBuffer;
  UINTN       Y;

  FrameBuffer          = (UINT32 *)This->Mode->FrameBufferBase;
  HorizontalResolution = This->Mode->Info->HorizontalResolution;
  WidthInBytes         = Width * RK_BYTES_PER_PIXEL;

  Status = LcdGraphicsBltCheckParameters (
             This,
             BltBuffer,
             BltOperation,
             SourceX,
             SourceY,
             DestinationX,
             DestinationY,
             Width,
             Height,
             Delta
             );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  switch (BltOperation) {
    case EfiBltVideoFill:
      SourceBuffer = (UINT32 *)BltBuffer;

      for (Y = 0; Y < Height; Y++) {
        DestinationBuffer = FrameBuffer +
                            (DestinationY + Y) * HorizontalResolution +
                            DestinationX;

        SetMem32 (DestinationBuffer, WidthInBytes, *SourceBuffer);
      }

      break;

    case EfiBltVideoToBltBuffer:
      if (Delta == 0) {
        Delta = WidthInBytes;
      }

      for (Y = 0; Y < Height; Y++) {
        SourceBuffer = FrameBuffer +
                       (SourceY + Y) * HorizontalResolution +
                       SourceX;

        DestinationBuffer = (UINT32 *)((UINTN)BltBuffer +
                                       (DestinationY + Y) * Delta +
                                       DestinationX * RK_BYTES_PER_PIXEL);

        CopyMem (DestinationBuffer, SourceBuffer, WidthInBytes);
      }

      break;

    case EfiBltBufferToVideo:
      if (Delta == 0) {
        Delta = WidthInBytes;
      }

      for (Y = 0; Y < Height; Y++) {
        SourceBuffer = (UINT32 *)((UINTN)BltBuffer +
                                  (SourceY + Y) * Delta +
                                  SourceX * RK_BYTES_PER_PIXEL);

        DestinationBuffer = FrameBuffer +
                            (DestinationY + Y) * HorizontalResolution +
                            DestinationX;

        CopyMem (DestinationBuffer, SourceBuffer, WidthInBytes);
      }

      break;

    case EfiBltVideoToVideo:
      if (SourceY < DestinationY) {
        for (Y = Height; Y-- > 0;) {
          SourceBuffer = FrameBuffer +
                         (SourceY + Y) * HorizontalResolution +
                         SourceX;

          DestinationBuffer = FrameBuffer +
                              (DestinationY + Y) * HorizontalResolution +
                              DestinationX;

          CopyMem (DestinationBuffer, SourceBuffer, WidthInBytes);
        }
      } else {
        for (Y = 0; Y < Height; Y++) {
          SourceBuffer = FrameBuffer +
                         (SourceY + Y) * HorizontalResolution +
                         SourceX;

          DestinationBuffer = FrameBuffer +
                              (DestinationY + Y) * HorizontalResolution +
                              DestinationX;

          CopyMem (DestinationBuffer, SourceBuffer, WidthInBytes);
        }
      }

      break;

    default:
      return EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}

/**
  The framebuffer is the panel's native scan, NativeWidth wide; the mode the
  GOP reports has the two dimensions swapped, and divided by the scale.

  90:  the rotated picture's top edge is the panel's right edge.
  270: the rotated picture's top edge is the panel's left edge.

  So one GOP column is Scale native lines, and a GOP pixel is a
  Scale x Scale block.  The framebuffer is write-combined: it is written in
  runs along native lines, and read in whole runs too, never per pixel.
**/
typedef struct {
  UINT32     *FrameBuffer;
  UINTN      NativeWidth;
  UINTN      NativeHeight;
  UINTN      Scale;
  BOOLEAN    Is270;
} LCD_ROTATION;

//
// Native pixels of one line that are put together on the stack before they
// are written.  Larger areas are drawn in strips of GOP rows this deep, which
// also keeps the part of the caller's buffer in use within the cache.
//
#define LCD_LINE_PIXELS  256

/**
  First native pixel, in address order, of the block of native lines that
  shows GOP column X from GOP row Y to GOP row Y + Rows - 1.
**/
STATIC
UINT32 *
LcdRotatedRun (
  IN CONST LCD_ROTATION  *Rot,
  IN UINTN               X,
  IN UINTN               Y,
  IN UINTN               Rows
  )
{
  UINTN  Line;
  UINTN  Column;

  if (Rot->Is270) {
    Line   = Rot->NativeHeight - (X + 1) * Rot->Scale;
    Column = Y * Rot->Scale;
  } else {
    Line   = X * Rot->Scale;
    Column = Rot->NativeWidth - (Y + Rows) * Rot->Scale;
  }

  return Rot->FrameBuffer + Line * Rot->NativeWidth + Column;
}

/**
  Read GOP column X, rows Y to Y + Rows - 1, as it lies in the framebuffer:
  Rows * Scale native pixels of the native line that holds the top-left
  corner of each GOP pixel.
**/
STATIC
VOID
LcdRotatedReadRun (
  IN  CONST LCD_ROTATION  *Rot,
  IN  UINTN               X,
  IN  UINTN               Y,
  IN  UINTN               Rows,
  OUT UINT32              *Line
  )
{
  UINT32  *Run;

  Run = LcdRotatedRun (Rot, X, Y, Rows);
  if (Rot->Is270) {
    Run += (Rot->Scale - 1) * Rot->NativeWidth;
  }

  CopyMem (Line, Run, Rows * Rot->Scale * RK_BYTES_PER_PIXEL);
}

/**
  Draw GOP column X, rows Y to Y + Rows - 1, from a line put together in
  framebuffer order.
**/
STATIC
VOID
LcdRotatedWriteRun (
  IN CONST LCD_ROTATION  *Rot,
  IN UINTN               X,
  IN UINTN               Y,
  IN UINTN               Rows,
  IN CONST UINT32        *Line
  )
{
  UINT32  *Run;
  UINTN   Index;

  Run = LcdRotatedRun (Rot, X, Y, Rows);
  for (Index = 0; Index < Rot->Scale; Index++) {
    CopyMem (Run, Line, Rows * Rot->Scale * RK_BYTES_PER_PIXEL);
    Run += Rot->NativeWidth;
  }
}

EFI_STATUS
EFIAPI
LcdGraphicsBltRotated (
  IN EFI_GRAPHICS_OUTPUT_PROTOCOL       *This,
  IN OUT EFI_GRAPHICS_OUTPUT_BLT_PIXEL  *BltBuffer  OPTIONAL,
  IN EFI_GRAPHICS_OUTPUT_BLT_OPERATION  BltOperation,
  IN UINTN                              SourceX,
  IN UINTN                              SourceY,
  IN UINTN                              DestinationX,
  IN UINTN                              DestinationY,
  IN UINTN                              Width,
  IN UINTN                              Height,
  IN UINTN                              Delta       OPTIONAL
  )
{
  EFI_STATUS    Status;
  LCD_ROTATION  Rot;
  UINT32        Line[LCD_LINE_PIXELS];
  UINT32        *Run;
  UINT32        Pixel;
  UINTN         BufferPixel;
  UINTN         BufferStep;
  UINTN         Corner;
  UINTN         StripRows;
  UINTN         Rows;
  UINTN         Done;
  UINTN         Y;
  UINTN         X;
  UINTN         Column;
  UINTN         Index;
  UINTN         Copy;

  Rot.Scale        = LcdGraphicsEffectiveScale ();
  Rot.FrameBuffer  = (UINT32 *)This->Mode->FrameBufferBase;
  Rot.NativeWidth  = This->Mode->Info->VerticalResolution * Rot.Scale;
  Rot.NativeHeight = This->Mode->Info->HorizontalResolution * Rot.Scale;
  Rot.Is270        = (LcdGraphicsEffectiveRotation () == 270);

  Status = LcdGraphicsBltCheckParameters (
             This,
             BltBuffer,
             BltOperation,
             SourceX,
             SourceY,
             DestinationX,
             DestinationY,
             Width,
             Height,
             Delta
             );
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Delta == 0) {
    Delta = Width * RK_BYTES_PER_PIXEL;
  }

  //
  // Along a native line GOP rows go down the picture at 270 and up it at 90.
  // Corner is where in its Scale native pixels a GOP pixel's top-left is.
  //
  BufferStep = Rot.Is270 ? Delta : (UINTN)0 - Delta;
  Corner     = Rot.Is270 ? 0 : Rot.Scale - 1;
  StripRows  = LCD_LINE_PIXELS / Rot.Scale;

  switch (BltOperation) {
    case EfiBltVideoFill:
      Run = LcdRotatedRun (
              &Rot,
              Rot.Is270 ? DestinationX + Width - 1 : DestinationX,
              DestinationY,
              Height
              );
      Pixel = *(UINT32 *)BltBuffer;

      for (Index = 0; Index < Width * Rot.Scale; Index++) {
        SetMem32 (Run, Height * Rot.Scale * RK_BYTES_PER_PIXEL, Pixel);
        Run += Rot.NativeWidth;
      }

      break;

    case EfiBltVideoToBltBuffer:
      for (Y = 0; Y < Height; Y += Rows) {
        Rows = MIN (StripRows, Height - Y);

        for (X = Width; X-- > 0;) {
          LcdRotatedReadRun (&Rot, SourceX + X, SourceY + Y, Rows, Line);

          BufferPixel = (UINTN)BltBuffer +
                        (DestinationY + Y) * Delta +
                        (DestinationX + X) * RK_BYTES_PER_PIXEL;
          if (!Rot.Is270) {
            BufferPixel += (Rows - 1) * Delta;
          }

          for (Index = Corner; Index < Rows * Rot.Scale; Index += Rot.Scale) {
            *(UINT32 *)BufferPixel = Line[Index];
            BufferPixel           += BufferStep;
          }
        }
      }

      break;

    case EfiBltBufferToVideo:
      for (Y = 0; Y < Height; Y += Rows) {
        Rows = MIN (StripRows, Height - Y);

        for (Column = 0; Column < Width; Column++) {
          // Down the framebuffer.
          X = Rot.Is270 ? Width - 1 - Column : Column;

          BufferPixel = (UINTN)BltBuffer +
                        (SourceY + Y) * Delta +
                        (SourceX + X) * RK_BYTES_PER_PIXEL;
          if (!Rot.Is270) {
            BufferPixel += (Rows - 1) * Delta;
          }

          for (Index = 0; Index < Rows * Rot.Scale;) {
            Pixel        = *(UINT32 *)BufferPixel;
            BufferPixel += BufferStep;
            for (Copy = 0; Copy < Rot.Scale; Copy++) {
              Line[Index++] = Pixel;
            }
          }

          LcdRotatedWriteRun (&Rot, DestinationX + X, DestinationY + Y, Rows, Line);
        }
      }

      break;

    case EfiBltVideoToVideo:
      //
      // The two areas may overlap: strips from the bottom when moving down,
      // columns from the right when moving right, so that nothing is
      // overwritten before it is read.
      //
      for (Done = 0; Done < Height; Done += Rows) {
        Rows = MIN (StripRows, Height - Done);
        Y    = (SourceY < DestinationY) ? Height - Done - Rows : Done;

        for (Column = 0; Column < Width; Column++) {
          X = (SourceX < DestinationX) ? Width - 1 - Column : Column;

          LcdRotatedReadRun (&Rot, SourceX + X, SourceY + Y, Rows, Line);

          if (Rot.Scale > 1) {
            for (Index = 0; Index < Rows * Rot.Scale;) {
              Pixel = Line[Index + Corner];
              for (Copy = 0; Copy < Rot.Scale; Copy++) {
                Line[Index++] = Pixel;
              }
            }
          }

          LcdRotatedWriteRun (&Rot, DestinationX + X, DestinationY + Y, Rows, Line);
        }
      }

      break;

    default:
      return EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}
