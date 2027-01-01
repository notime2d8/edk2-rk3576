/** @file
  The second copy of the variable store on SD and eMMC.

  The store is written in place, so a power cut in the middle leaves half of
  the new one and half of the old one. A complete copy is therefore written
  first, right behind the store, and marked as pending; then the store; then
  the mark is taken away. At the next start a pending copy that is complete
  and differs from the store means that the store was cut off: the copy is the
  newer one and replaces it. Without the mark the copy is ignored, so a store
  that a flash or an older firmware put there stays.

  The decisions only, for the driver and for scripts/tests/fvb-backup-host.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef FVB_BACKUP_H_
#define FVB_BACKUP_H_

#define FVB_BACKUP_SIGNATURE    SIGNATURE_64 ('R', 'K', 'F', 'V', 'B', 'B', 'K', '1')
#define FVB_BACKUP_DATA_OFFSET  SIZE_4KB

typedef struct {
  UINT64    Signature;
  UINT32    HeaderSize;
  UINT32    DataSize;
  UINT32    DataCrc;
  UINT32    Pending;     // the store is not known to be complete
  UINT32    Reserved;    // 0
  UINT32    HeaderCrc;   // CRC32 of this header up to here
} FVB_BACKUP_HEADER;

typedef enum {
  FvbBackupIgnore,       // nothing pending, or the copy itself was cut off
  FvbBackupSettle,       // the store is complete: only take the mark away
  FvbBackupRestore       // the store was cut off
} FVB_BACKUP_ACTION;

typedef UINT32 (*FVB_BACKUP_CRC)(
  VOID   *Data,
  UINTN  Size
  );

STATIC
inline
VOID
FvbBackupSeal (
  OUT FVB_BACKUP_HEADER  *Header,
  IN  UINT32             DataSize,
  IN  UINT32             DataCrc,
  IN  BOOLEAN            Pending,
  IN  FVB_BACKUP_CRC     Crc
  )
{
  Header->Signature  = FVB_BACKUP_SIGNATURE;
  Header->HeaderSize = sizeof (*Header);
  Header->DataSize   = DataSize;
  Header->DataCrc    = DataCrc;
  Header->Pending    = Pending ? 1 : 0;
  Header->Reserved   = 0;
  Header->HeaderCrc  = Crc (Header, sizeof (*Header) - sizeof (UINT32));
}

STATIC
inline
FVB_BACKUP_ACTION
FvbBackupDecide (
  IN FVB_BACKUP_HEADER  *Header,
  IN UINT32             DataSize,
  IN VOID               *Copy,
  IN VOID               *Store,
  IN FVB_BACKUP_CRC     Crc
  )
{
  if (  (Header->Signature != FVB_BACKUP_SIGNATURE)
     || (Header->HeaderSize != sizeof (*Header))
     || (Header->DataSize != DataSize)
     || (Header->HeaderCrc != Crc (Header, sizeof (*Header) - sizeof (UINT32)))
     || (Header->Pending != 1)
     || (Header->DataCrc != Crc (Copy, DataSize)))
  {
    return FvbBackupIgnore;
  }

  return (Header->DataCrc == Crc (Store, DataSize)) ? FvbBackupSettle : FvbBackupRestore;
}

#endif
