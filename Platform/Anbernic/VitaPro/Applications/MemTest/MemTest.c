// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// RG Vita Pro memory test. It claims nearly all free RAM, writes a pattern,
// checks it at once and again after a hold, and repeats with other patterns
// until a key is pressed.
//
// The hold is the point of it. Windows reports bugcheck 0x1A with
// parameter 0x5100 when a page-table page for unused address space is no
// longer all zeros. Such pages are written once and then left alone, so a
// DRAM cell that loses its charge between refreshes shows up there first.
// The hold gives every cell the same chance to do so here.
//
// Run it from the firmware's boot menu (Boot From File). Any key or button
// stops it after the current step.

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/TimerLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiLib.h>

#define MAX_REGIONS     128
#define MIN_REGION      SIZE_16MB   // smaller free ranges stay with the firmware
#define KEEP_FREE       SIZE_64MB   // taken off the largest range
#define HOLD_SECONDS    60
#define MAX_REPORTED    16
#define PATTERN_ADDRESS 0xFFFFFFFFFFFFFFFEULL
#define PATTERN_RANDOM  0xFFFFFFFFFFFFFFFDULL

typedef struct {
  EFI_PHYSICAL_ADDRESS    Base;
  UINT64                  Size;
} REGION;

STATIC REGION  mRegion[MAX_REGIONS];
STATIC UINTN   mRegions;
STATIC UINT64  mTotal;
STATIC UINT64  mErrors;
STATIC UINT64  mSetBits;     // read 1 where 0 was written
STATIC UINT64  mClearedBits; // read 0 where 1 was written
STATIC UINT64  mStart;

STATIC CONST UINT64  mPatterns[] = {
  0x0000000000000000ULL, 0xFFFFFFFFFFFFFFFFULL, 0x5555555555555555ULL,
  0xAAAAAAAAAAAAAAAAULL, PATTERN_ADDRESS, PATTERN_RANDOM
};

STATIC
UINT64
Seconds (
  VOID
  )
{
  return DivU64x32 (GetTimeInNanoSecond (GetPerformanceCounter () - mStart), 1000000000U);
}

STATIC
BOOLEAN
KeyPressed (
  VOID
  )
{
  EFI_INPUT_KEY  Key;

  return !EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key));
}

// A 64-bit xorshift: the same sequence for the write and for each check.
STATIC
UINT64
NextRandom (
  IN OUT UINT64  *State
  )
{
  UINT64  Value = *State;

  Value ^= LShiftU64 (Value, 13);
  Value ^= RShiftU64 (Value, 7);
  Value ^= LShiftU64 (Value, 17);
  *State = Value;
  return Value;
}

STATIC
VOID
ClaimMemory (
  VOID
  )
{
  EFI_MEMORY_DESCRIPTOR  *Map;
  EFI_MEMORY_DESCRIPTOR  *Entry;
  UINTN                  MapSize;
  UINTN                  MapKey;
  UINTN                  EntrySize;
  UINT32                 Version;
  UINTN                  Index;
  UINTN                  Largest;
  EFI_STATUS             Status;

  MapSize = 0;
  Map     = NULL;
  Status  = gBS->GetMemoryMap (&MapSize, NULL, &MapKey, &EntrySize, &Version);
  if (Status != EFI_BUFFER_TOO_SMALL) {
    return;
  }

  // Room for the entries this allocation itself adds.
  MapSize += 16 * EntrySize;
  Map      = AllocatePool (MapSize);
  if ((Map == NULL) || EFI_ERROR (gBS->GetMemoryMap (&MapSize, Map, &MapKey, &EntrySize, &Version))) {
    return;
  }

  Largest = 0;
  for (Index = 0; Index < MapSize / EntrySize && mRegions < MAX_REGIONS; Index++) {
    Entry = (EFI_MEMORY_DESCRIPTOR *)((UINT8 *)Map + Index * EntrySize);
    if ((Entry->Type != EfiConventionalMemory) || (LShiftU64 (Entry->NumberOfPages, EFI_PAGE_SHIFT) < MIN_REGION)) {
      continue;
    }

    mRegion[mRegions].Base = Entry->PhysicalStart;
    mRegion[mRegions].Size = LShiftU64 (Entry->NumberOfPages, EFI_PAGE_SHIFT);
    if (mRegion[mRegions].Size > mRegion[Largest].Size) {
      Largest = mRegions;
    }

    mRegions++;
  }

  FreePool (Map);
  if (mRegions == 0) {
    return;
  }

  // The console, the timer and this program's own pool need some memory.
  mRegion[Largest].Size -= KEEP_FREE;

  for (Index = 0; Index < mRegions;) {
    Status = gBS->AllocatePages (
                    AllocateAddress,
                    EfiLoaderData,
                    EFI_SIZE_TO_PAGES ((UINTN)mRegion[Index].Size),
                    &mRegion[Index].Base
                    );
    if (EFI_ERROR (Status)) {
      // Taken since the map was read: drop it.
      CopyMem (&mRegion[Index], &mRegion[mRegions - 1], sizeof (REGION));
      mRegions--;
      continue;
    }

    mTotal += mRegion[Index].Size;
    Index++;
  }
}

STATIC
VOID
Fill (
  IN UINT64  Pattern
  )
{
  UINTN   Index;
  UINT64  *Word;
  UINT64  *End;
  UINT64  State;

  for (Index = 0; Index < mRegions; Index++) {
    Word  = (UINT64 *)(UINTN)mRegion[Index].Base;
    End   = (UINT64 *)(UINTN)(mRegion[Index].Base + mRegion[Index].Size);
    State = mRegion[Index].Base | 1;
    if (Pattern == PATTERN_ADDRESS) {
      for ( ; Word < End; Word++) {
        *Word = (UINT64)(UINTN)Word;
      }
    } else if (Pattern == PATTERN_RANDOM) {
      for ( ; Word < End; Word++) {
        *Word = NextRandom (&State);
      }
    } else {
      SetMem64 (Word, (UINTN)mRegion[Index].Size, Pattern);
    }
  }
}

STATIC
VOID
Report (
  IN UINT64  *Word,
  IN UINT64  Expected,
  IN UINT64  Actual
  )
{
  UINT64  Flipped = Expected ^ Actual;
  UINTN   Bit;

  for (Bit = 0; Bit < 64; Bit++) {
    if ((RShiftU64 (Flipped, Bit) & 1) != 0) {
      if ((RShiftU64 (Actual, Bit) & 1) != 0) {
        mSetBits++;
      } else {
        mClearedBits++;
      }
    }
  }

  if (mErrors++ < MAX_REPORTED) {
    Print (L"  ERROR at 0x%lx: wrote %016lx, read %016lx, bits %016lx\n", (UINT64)(UINTN)Word, Expected, Actual, Flipped);
  }
}

STATIC
VOID
Check (
  IN UINT64  Pattern
  )
{
  UINTN   Index;
  UINT64  *Word;
  UINT64  *End;
  UINT64  State;
  UINT64  Expected;

  for (Index = 0; Index < mRegions; Index++) {
    Word  = (UINT64 *)(UINTN)mRegion[Index].Base;
    End   = (UINT64 *)(UINTN)(mRegion[Index].Base + mRegion[Index].Size);
    State = mRegion[Index].Base | 1;
    for ( ; Word < End; Word++) {
      if (Pattern == PATTERN_ADDRESS) {
        Expected = (UINT64)(UINTN)Word;
      } else if (Pattern == PATTERN_RANDOM) {
        Expected = NextRandom (&State);
      } else {
        Expected = Pattern;
      }

      if (*Word != Expected) {
        Report (Word, Expected, *Word);
      }
    }
  }
}

STATIC
CONST CHAR16 *
PatternName (
  IN UINT64  Pattern
  )
{
  switch (Pattern) {
    case 0x0000000000000000ULL: return L"all zeros";
    case 0xFFFFFFFFFFFFFFFFULL: return L"all ones";
    case 0x5555555555555555ULL: return L"0101";
    case 0xAAAAAAAAAAAAAAAAULL: return L"1010";
    case PATTERN_ADDRESS:       return L"own address";
    default:                    return L"random";
  }
}

// Wait with the CPU busy, so the board is at least a little warm.
STATIC
BOOLEAN
Hold (
  IN UINTN  HoldSeconds
  )
{
  UINT64  Until = Seconds () + HoldSeconds;

  while (Seconds () < Until) {
    if (KeyPressed ()) {
      return FALSE;
    }

    MicroSecondDelay (100000);
  }

  return TRUE;
}

EFI_STATUS
EFIAPI
UefiMain (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  UINTN    Pass;
  UINTN    Index;
  BOOLEAN  Stop;

  mStart = GetPerformanceCounter ();
  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  gST->ConOut->ClearScreen (gST->ConOut);
  Print (L"RG Vita Pro memory test\n");
  ClaimMemory ();
  if (mRegions == 0) {
    Print (L"No free memory could be claimed.\n");
    gBS->Stall (5000000);
    return EFI_OUT_OF_RESOURCES;
  }

  Print (L"Testing %lu MB in %u ranges. Each step: write, check, hold %u s, check.\n", RShiftU64 (mTotal, 20), (UINT32)mRegions, HOLD_SECONDS);
  Print (L"Press any key or button to stop.\n\n");

  // Drop keys left over from the boot menu.
  while (KeyPressed ()) {
  }

  Stop = FALSE;
  for (Pass = 1; !Stop; Pass++) {
    for (Index = 0; Index < ARRAY_SIZE (mPatterns) && !Stop; Index++) {
      Print (L"[%5lu s] pass %u, %s: write", Seconds (), (UINT32)Pass, PatternName (mPatterns[Index]));
      Fill (mPatterns[Index]);
      Print (L", check");
      Check (mPatterns[Index]);
      Print (L", hold");
      if (!Hold (HOLD_SECONDS)) {
        Stop = TRUE;
      }

      Print (L", check");
      Check (mPatterns[Index]);
      Print (L". Errors so far: %lu\n", mErrors);
      Stop = Stop || KeyPressed ();
    }
  }

  Print (L"\nStopped after %lu s. %lu MB tested.\n", Seconds (), RShiftU64 (mTotal, 20));
  if (mErrors == 0) {
    Print (L"RESULT: no errors.\n");
  } else {
    Print (L"RESULT: %lu bad words. Bits read as 1 where 0 was written: %lu. Bits read as 0 where 1 was written: %lu.\n", mErrors, mSetBits, mClearedBits);
  }

  Print (L"Press a key to leave.\n");
  while (KeyPressed ()) {
  }

  while (!KeyPressed ()) {
    gBS->Stall (100000);
  }

  for (Index = 0; Index < mRegions; Index++) {
    gBS->FreePages (mRegion[Index].Base, EFI_SIZE_TO_PAGES ((UINTN)mRegion[Index].Size));
  }

  return EFI_SUCCESS;
}
