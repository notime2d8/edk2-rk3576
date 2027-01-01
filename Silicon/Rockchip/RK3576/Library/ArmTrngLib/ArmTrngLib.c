/** @file
 *
 *  ArmTrngLib on the RK3576's own random number generator (non-secure), as
 *  its BL31 has no TRNG service.  RngDxe offers it as the raw algorithm of
 *  EFI_RNG_PROTOCOL, from which an OS loader takes its first random numbers.
 *
 *  Registers: Linux drivers/char/hw_random/rockchip-rng.c (rk3576_rng_read).
 *
 *  SPDX-License-Identifier: BSD-2-Clause-Patent
 *
 **/

#include <Uefi.h>
#include <Library/ArmTrngLib.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

#define RKRNG_BASE   0x2A410000UL
#define RKRNG_CTRL   (RKRNG_BASE + 0x10)
#define RKRNG_STATE  (RKRNG_BASE + 0x14)
#define  RKRNG_TRNG  BIT4               /* asked for in CTRL, ready in STATE */
#define RKRNG_DATA   (RKRNG_BASE + 0x50)

#define RKRNG_WORDS       8
#define RKRNG_TIMEOUT_US  10000         /* 32 bytes take about 130 */

#define CRU_HCLK_TRNG_NS_GATE  0x27200C48UL /* bit 13, 1 = off */

/* The 32 bytes before, to notice a generator that is stuck. */
STATIC UINT32  mLast[RKRNG_WORDS];

STATIC
RETURN_STATUS
ReadBlock (
  OUT UINT32  *Block
  )
{
  UINTN  Index;
  UINTN  Waited;

  MmioWrite32 (CRU_HCLK_TRNG_NS_GATE, BIT13 << 16);
  MmioWrite32 (RKRNG_CTRL, (RKRNG_TRNG << 16) | RKRNG_TRNG);

  for (Waited = 0; (MmioRead32 (RKRNG_STATE) & RKRNG_TRNG) == 0; Waited += 10) {
    if (Waited >= RKRNG_TIMEOUT_US) {
      return RETURN_NOT_READY;
    }

    MicroSecondDelay (10);
  }

  MmioWrite32 (RKRNG_STATE, RKRNG_TRNG);

  for (Index = 0; Index < RKRNG_WORDS; Index++) {
    Block[Index] = MmioRead32 (RKRNG_DATA + Index * sizeof (UINT32));
  }

  if (CompareMem (Block, mLast, sizeof (mLast)) == 0) {
    return RETURN_NOT_READY;
  }

  CopyMem (mLast, Block, sizeof (mLast));
  return RETURN_SUCCESS;
}

/* Interface version 1.0.  Unsupported when the generator does not answer. */
RETURN_STATUS
EFIAPI
GetArmTrngVersion (
  OUT UINT16  *MajorRevision,
  OUT UINT16  *MinorRevision
  )
{
  UINT32  Block[RKRNG_WORDS];

  if ((MajorRevision == NULL) || (MinorRevision == NULL)) {
    return RETURN_INVALID_PARAMETER;
  }

  if (RETURN_ERROR (ReadBlock (Block))) {
    return RETURN_UNSUPPORTED;
  }

  *MajorRevision = 1;
  *MinorRevision = 0;
  return RETURN_SUCCESS;
}

RETURN_STATUS
EFIAPI
GetArmTrngUuid (
  OUT GUID  *Guid
  )
{
  return RETURN_UNSUPPORTED;
}

UINTN
EFIAPI
GetArmTrngMaxSupportedEntropyBits (
  VOID
  )
{
  return RKRNG_WORDS * 32;
}

RETURN_STATUS
EFIAPI
GetArmTrngEntropy (
  IN  UINTN  EntropyBits,
  IN  UINTN  BufferSize,
  OUT UINT8  *Buffer
  )
{
  UINT32         Block[RKRNG_WORDS];
  UINTN          Length;
  RETURN_STATUS  Status;

  if ((EntropyBits == 0) || (EntropyBits > GetArmTrngMaxSupportedEntropyBits ()) || (Buffer == NULL)) {
    return RETURN_INVALID_PARAMETER;
  }

  Length = (EntropyBits + 7) / 8;
  if (Length > BufferSize) {
    return RETURN_BAD_BUFFER_SIZE;
  }

  Status = ReadBlock (Block);
  if (!RETURN_ERROR (Status)) {
    CopyMem (Buffer, Block, Length);
  }

  ZeroMem (Block, sizeof (Block));
  return Status;
}
