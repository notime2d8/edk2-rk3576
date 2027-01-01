// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Cuts the power at every sector of a save, in both orders in which a card may
// write a transfer, and starts again: the store must be the old one or the new
// one, never a mix.
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint64_t UINT64;
typedef uint32_t UINT32;
typedef uintptr_t UINTN;
typedef unsigned char BOOLEAN;
typedef void VOID;
#define STATIC static
#define IN
#define OUT
#define TRUE 1
#define FALSE 0
#define SIZE_4KB 4096
#define SIGNATURE_64(a,b,c,d,e,f,g,h) \
  ((UINT64)(a) | (UINT64)(b) << 8 | (UINT64)(c) << 16 | (UINT64)(d) << 24 | \
   (UINT64)(e) << 32 | (UINT64)(f) << 40 | (UINT64)(g) << 48 | (UINT64)(h) << 56)
#include "../../../Silicon/Rockchip/Drivers/RkFvbDxe/FvbBackup.h"

#define SECTOR 512
#define STORE  (16 * 1024)
#define COPY   STORE
#define DISK   (STORE + FVB_BACKUP_DATA_OFFSET + STORE)

static uint8_t Disk[DISK];
static int     Left;       // sectors until the power goes, -1: it stays
static int     Backward;

static UINT32 Crc (VOID *Data, UINTN Size)
{
  uint8_t *P = Data; UINT32 C = ~0u;
  while (Size--) { C ^= *P++; for (int K = 0; K < 8; K++) C = (C >> 1) ^ (0xEDB88320u & -(C & 1)); }
  return ~C;
}

static int Write (size_t At, const void *Data, size_t Size)
{
  size_t N = Size / SECTOR;
  for (size_t I = 0; I < N; I++) {
    size_t S = Backward ? N - 1 - I : I;
    if (Left == 0) return 0;
    if (Left > 0) Left--;
    memcpy (Disk + At + S * SECTOR, (const uint8_t *)Data + S * SECTOR, SECTOR);
  }
  return 1;
}

static int Mark (UINT32 DataCrc, int Pending)
{
  uint8_t Page[FVB_BACKUP_DATA_OFFSET] = { 0 };
  FvbBackupSeal ((FVB_BACKUP_HEADER *)Page, STORE, DataCrc, Pending, Crc);
  return Write (COPY, Page, SECTOR);
}

// What FvbDiskSave does.
static int Save (uint8_t *Store)
{
  static uint8_t Buffer[FVB_BACKUP_DATA_OFFSET + STORE];
  memset (Buffer, 0, sizeof (Buffer));
  memcpy (Buffer + FVB_BACKUP_DATA_OFFSET, Store, STORE);
  FvbBackupSeal ((FVB_BACKUP_HEADER *)Buffer, STORE, Crc (Store, STORE), TRUE, Crc);
  return Write (COPY, Buffer, sizeof (Buffer)) && Write (0, Store, STORE) && Mark (Crc (Store, STORE), FALSE);
}

// What FvbDiskBackupCheck does.
static FVB_BACKUP_ACTION Start (void)
{
  uint8_t *Copy = Disk + COPY + FVB_BACKUP_DATA_OFFSET;
  FVB_BACKUP_ACTION A = FvbBackupDecide ((FVB_BACKUP_HEADER *)(Disk + COPY), STORE, Copy, Disk, Crc);
  if (A == FvbBackupRestore && !Write (0, Copy, STORE)) return A;
  if (A != FvbBackupIgnore) Mark (Crc (Copy, STORE), FALSE);
  return A;
}

int main (void)
{
  static uint8_t Old[STORE], New[STORE], Before[DISK];
  int Fails = 0, Cuts = 0, Restored = 0;
  const int Total = (STORE + FVB_BACKUP_DATA_OFFSET + STORE) / SECTOR + 1;

  for (int I = 0; I < STORE; I++) { Old[I] = rand (); New[I] = rand (); }

  for (int First = 0; First < 2; First++)            // no copy on the card yet, or an older one
  for (Backward = 0; Backward < 2; Backward++)
  for (int Cut = 0; Cut <= Total; Cut++)
  for (int Again = -1; Again <= STORE / SECTOR + 1; Again++) {   // a second cut, during the repair
    memset (Disk, 0, sizeof (Disk));
    Left = -1;
    if (First) { memcpy (Disk, Old, STORE); } else { Save (Old); }
    Left = Cut;
    int Done = Save (New);
    if (Done != (Cut >= Total)) { printf ("FAIL: %d sectors do not end a save\n", Cut); Fails++; }
    memcpy (Before, Disk, sizeof (Disk));
    Left = Again;
    Restored += Start () == FvbBackupRestore;
    Left = -1;
    Start ();
    Cuts++;
    int IsOld = !memcmp (Disk, Old, STORE), IsNew = !memcmp (Disk, New, STORE);
    if (!IsOld && !IsNew) { printf ("FAIL: a mix after a cut at %d, order %d\n", Cut, Backward); Fails++; }
    if (Done && !IsNew)   { printf ("FAIL: a finished save is lost\n"); Fails++; }
    if (Start () != FvbBackupIgnore) { printf ("FAIL: it does not settle\n"); Fails++; }
  }

  // A store that something else wrote after a finished save stays.
  memset (Disk, 0, sizeof (Disk)); Left = -1; Backward = 0;
  Save (New); memset (Disk, 0xFF, STORE);
  if (Start () != FvbBackupIgnore || Disk[0] != 0xFF) { printf ("FAIL: a new flash is undone\n"); Fails++; }
  if (Restored == 0) { printf ("FAIL: nothing was ever restored\n"); Fails++; }

  printf ("fvb-backup: %d power cuts, %d repairs, %d failed\n", Cuts, Restored, Fails);
  return Fails != 0;
}
