/** @file
  Memory and RAM disk from the device tree the previous stage handed over.

  The previous stage (a Linux-style boot loader) passes the physical address
  of a flattened device tree in x0, which SEC keeps in a HOB. Its /memory
  nodes list the real DRAM and its /reserved-memory nodes list what the
  secure side owns. Without the vendor memory manager the firmware only knows
  the few regions of its own memory map, so:

  * DRAM that no firmware region claims and no reserved-memory node covers is
    added to the GCD as system memory inside the windows mapped by SEC;
  * the initrd the loader placed in memory (/chosen linux,initrd-start/-end)
    is published as a read-only block device, so a FAT image in the boot
    image's ramdisk shows up as a normal volume.

  Usable memory quantities and reservations come from the live DT.
**/

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>
/* MmioRead32/MmioWrite32, for the interrupt-controller probe below. */
#include <Library/IoLib.h>
#include <Library/MemoryAllocationLib.h>
#include <Library/PcdLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <UkeDramRanges.h>
#include <UkeMemStatus.h>
#include <Protocol/BlockIo.h>
#include <Guid/EventGroup.h>
#include <Protocol/DevicePath.h>

#include "UkePersist.h"
#include "UkePramLog.h"

#define MAX_RANGES        64
#define MIN_PIECE_SIZE    SIZE_16MB
#define LOW_DRAM_LIMIT    SIZE_2GB     // DarwinBoot wants one contiguous 1 GiB window

typedef struct {
  UINT64  Base;
  UINT64  End;       // exclusive
} RANGE;

STATIC UKE_MEM_STATUS  mMemStatus;

//
// The prefix of XNU's struct embedded_panic_header (osfmk/kern/debug.h) that this driver reads.
// That header is __attribute__((packed)), so eph_panic_flags_t (a uint64_t) follows eph_version with
// no padding: eph_panic_log_offset is at 0x14 and eph_panic_log_len at 0x18, and sizeof is 225. This
// struct is packed for the same reason -- without it the compiler puts the flags at 0x10 and both
// offsets below move by four, which is exactly the bug this replaced. Nothing past the length is
// needed here. The layout is asserted below rather than
// trusted, because reading the wrong offset would report a length that fails the sanity checks and
// leave the panic unreadable exactly when it matters.
//
typedef struct {
  UINT32    Magic;
  UINT32    Crc;
  UINT32    Version;
  UINT64    PanicFlags;
  UINT32    LogOffset;
  UINT32    LogLen;
} __attribute__((packed)) UKE_PANIC_HEADER_PREFIX;

#define UKE_PANIC_MAGIC  0x46554E4B  /* EMBEDDED_PANIC_MAGIC ("FUNK"), written by the kernel */

STATIC_ASSERT (OFFSET_OF (UKE_PANIC_HEADER_PREFIX, LogOffset) == 0x14, "panic header offset moved");
STATIC_ASSERT (OFFSET_OF (UKE_PANIC_HEADER_PREFIX, LogLen) == 0x18, "panic header length moved");

STATIC
UINT64
ReadCells (
  IN CONST VOID  *Data,
  IN UINT32      Cells
  )
{
  if (Cells == 2) {
    return Fdt64ToCpu (ReadUnaligned64 (Data));
  }

  return Fdt32ToCpu (ReadUnaligned32 (Data));
}

STATIC
UINT32
GetCells (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN CONST CHAR8 *Name,
  IN UINT32      Default
  )
{
  CONST VOID  *Prop;
  INT32       Length;

  Prop = FdtGetProp (Fdt, Node, Name, &Length);
  if ((Prop == NULL) || (Length != sizeof (UINT32))) {
    return Default;
  }

  return Fdt32ToCpu (ReadUnaligned32 (Prop));
}

STATIC
UINTN
CollectReg (
  IN     CONST VOID  *Fdt,
  IN     INT32       Node,
  IN     UINT32      AddressCells,
  IN     UINT32      SizeCells,
  IN OUT RANGE       *Ranges,
  IN     UINTN       Count
  )
{
  CONST UINT8  *Reg;
  INT32        Length;
  UINT32       Entry;
  INT32        Offset;
  UINT64       Base;
  UINT64       Size;

  Reg = FdtGetProp (Fdt, Node, "reg", &Length);
  if (Reg == NULL) {
    return Count;
  }

  Entry = (AddressCells + SizeCells) * sizeof (UINT32);
  for (Offset = 0; (Offset + (INT32)Entry <= Length) && (Count < MAX_RANGES); Offset += Entry) {
    Base = ReadCells (Reg + Offset, AddressCells);
    Size = ReadCells (Reg + Offset + AddressCells * sizeof (UINT32), SizeCells);
    if ((Size != 0) && (Base + Size > Base)) {
      Ranges[Count].Base = Base;
      Ranges[Count].End  = Base + Size;
      Count++;
    }
  }

  return Count;
}

/**
  Remove every part of Pieces[] that lies inside Cut.
**/
STATIC
UINTN
Subtract (
  IN OUT RANGE  *Pieces,
  IN     UINTN  Count,
  IN     RANGE  Cut
  )
{
  UINTN  Index;
  UINTN  Result;
  RANGE  Out[MAX_RANGES];

  Result = 0;
  for (Index = 0; Index < Count; Index++) {
    if ((Cut.End <= Pieces[Index].Base) || (Cut.Base >= Pieces[Index].End)) {
      if (Result < MAX_RANGES) {
        Out[Result++] = Pieces[Index];
      }

      continue;
    }

    if ((Cut.Base > Pieces[Index].Base) && (Result < MAX_RANGES)) {
      Out[Result].Base  = Pieces[Index].Base;
      Out[Result].End   = Cut.Base;
      Result++;
    }

    if ((Cut.End < Pieces[Index].End) && (Result < MAX_RANGES)) {
      Out[Result].Base  = Cut.End;
      Out[Result].End   = Pieces[Index].End;
      Result++;
    }
  }

  CopyMem (Pieces, Out, Result * sizeof (RANGE));
  return Result;
}

STATIC
BOOLEAN
ReadInitrdRange (
  IN  CONST VOID  *Fdt,
  OUT UINT64      *Start,
  OUT UINT64      *End
  )
{
  INT32       Chosen;
  CONST VOID  *StartProp;
  CONST VOID  *EndProp;
  INT32       StartLength;
  INT32       EndLength;

  Chosen = FdtPathOffset (Fdt, "/chosen");
  if (Chosen < 0) {
    return FALSE;
  }

  StartProp = FdtGetProp (Fdt, Chosen, "linux,initrd-start", &StartLength);
  EndProp   = FdtGetProp (Fdt, Chosen, "linux,initrd-end", &EndLength);
  if ((StartProp == NULL) || (EndProp == NULL) ||
      ((StartLength != 4) && (StartLength != 8)) ||
      ((EndLength != 4) && (EndLength != 8)))
  {
    return FALSE;
  }

  *Start = ReadCells (StartProp, StartLength / 4);
  *End   = ReadCells (EndProp, EndLength / 4);
  return TRUE;
}

STATIC
UINT64
AddMemoryWindow (
  IN CONST RANGE  *Holes,
  IN UINTN        HoleCount,
  IN CONST RANGE  *ReservedRanges,
  IN UINTN        ReservedCount,
  IN RANGE        Window,
  IN UINT64       Limit
  )
{
  EFI_STATUS  Status;
  RANGE       Pieces[MAX_RANGES];
  UINTN       PieceCount;
  UINTN       Index;
  UINTN       Other;
  UINT64      Added;
  UINT64      Base;
  UINT64      End;

  Added = 0;
  for (Index = 0; (Index < HoleCount) && (Added < Limit); Index++) {
    Pieces[0]  = Holes[Index];
    PieceCount = 1;
    for (Other = 0; Other < ReservedCount; Other++) {
      PieceCount = Subtract (Pieces, PieceCount, ReservedRanges[Other]);
    }

    for (Other = 0; (Other < PieceCount) && (Added < Limit); Other++) {
      Base = ALIGN_VALUE (MAX (Pieces[Other].Base, Window.Base), SIZE_2MB);
      End  = MIN (Pieces[Other].End, Window.End) & ~((UINT64)SIZE_2MB - 1);
      if ((End <= Base) || (End - Base < MIN_PIECE_SIZE)) {
        continue;
      }

      End = MIN (End, Base + (Limit - Added));

      //
      // Add and map before anything can allocate from it.
      //
      Status = gDS->AddMemorySpace (
                      EfiGcdMemoryTypeSystemMemory,
                      Base,
                      End - Base,
                      EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB
                      );
      if (!EFI_ERROR (Status)) {
        Status = gDS->SetMemorySpaceAttributes (Base, End - Base, EFI_MEMORY_WB);
        if (EFI_ERROR (Status)) {
          gDS->RemoveMemorySpace (Base, End - Base);
        } else {
          Added += End - Base;
        }
      }

      DEBUG ((DEBUG_WARN , "UKEMEM: system memory 0x%lx-0x%lx %r\n", Base, End - 1, Status));
    }
  }

  return Added;
}

STATIC
VOID
AddMemory (
  IN CONST VOID  *Fdt
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  *Map;
  UINTN                            MapCount;
  INT32                            Root;
  INT32                            Node;
  INT32                            Reserved;
  INT32                            Length;
  CONST CHAR8                      *Type;
  UINT32                           AddressCells;
  UINT32                           SizeCells;
  RANGE                            Banks[MAX_RANGES];
  RANGE                            Holes[MAX_RANGES];
  RANGE                            Pieces[MAX_RANGES];
  UINTN                            BankCount;
  UINTN                            HoleCount;
  UINTN                            PieceCount;
  UINTN                            ReservedCount;
  RANGE                            ReservedRanges[MAX_RANGES + 2];
  UINTN                            Index;
  UINTN                            Other;
  UINT64                           LowAdded;
  UINT64                           HighAdded;
  UINT64                           Base;
  UINT64                           End;

  Root         = FdtPathOffset (Fdt, "/");
  AddressCells = GetCells (Fdt, Root, "#address-cells", 2);
  SizeCells    = GetCells (Fdt, Root, "#size-cells", 2);

  BankCount = 0;
  for (Node = FdtFirstSubnode (Fdt, Root); Node >= 0; Node = FdtNextSubnode (Fdt, Node)) {
    Type = FdtGetProp (Fdt, Node, "device_type", &Length);
    if ((Type != NULL) && (AsciiStrCmp (Type, "memory") == 0)) {
      BankCount = CollectReg (Fdt, Node, AddressCells, SizeCells, Banks, BankCount);
    }
  }

  ReservedCount = 0;
  Reserved      = FdtPathOffset (Fdt, "/reserved-memory");
  if (Reserved >= 0) {
    UINT32  ResAddress = GetCells (Fdt, Reserved, "#address-cells", AddressCells);
    UINT32  ResSize    = GetCells (Fdt, Reserved, "#size-cells", SizeCells);

    for (Node = FdtFirstSubnode (Fdt, Reserved); Node >= 0; Node = FdtNextSubnode (Fdt, Node)) {
      ReservedCount = CollectReg (Fdt, Node, ResAddress, ResSize, ReservedRanges, ReservedCount);
    }
  }

  DEBUG ((DEBUG_WARN , "UKEMEM: DT has %u memory ranges and %u reserved ranges\n", (UINT32)BankCount, (UINT32)ReservedCount));
  for (Index = 0; Index < BankCount; Index++) {
    DEBUG ((DEBUG_WARN , "UKEMEM: DT memory %u: 0x%lx-0x%lx\n", (UINT32)Index, Banks[Index].Base, Banks[Index].End));
  }
  if (BankCount == 0) {
    return;
  }

  Status = gDS->GetMemorySpaceMap (&MapCount, &Map);
  if (EFI_ERROR (Status)) {
    return;
  }

  //
  // MemoryMapLib declares the baseline high banks from the reference device.
  // On a unit whose live DT has less DRAM there, or reserves part of it, those pages fault when touched (a
  // DarwinBoot file read at 0xAFD229000 took a synchronous external abort). Fence every free page of that
  // static system memory that the live DT does not describe as usable DRAM, so nothing allocates from it.
  //
  for (Other = 0; Other < MapCount; Other++) {
    if ((Map[Other].GcdMemoryType != EfiGcdMemoryTypeSystemMemory) || (Map[Other].BaseAddress < SIZE_4GB)) {
      continue;
    }

    Pieces[0].Base = Map[Other].BaseAddress;
    Pieces[0].End  = Map[Other].BaseAddress + Map[Other].Length;
    PieceCount     = 1;
    for (Index = 0; Index < BankCount; Index++) {
      PieceCount = Subtract (Pieces, PieceCount, Banks[Index]);
    }

    for (Index = 0; Index < ReservedCount; Index++) {
      if (ReservedRanges[Index].End > Map[Other].BaseAddress) {
        RANGE  Cut[MAX_RANGES];
        UINTN  CutCount;

        Cut[0]   = ReservedRanges[Index];
        CutCount = 1;
        CutCount = Subtract (Cut, CutCount, (RANGE){ 0, Map[Other].BaseAddress });
        CutCount = Subtract (Cut, CutCount, (RANGE){ Map[Other].BaseAddress + Map[Other].Length, MAX_UINT64 });
        if ((CutCount == 1) && (PieceCount < MAX_RANGES)) {
          Pieces[PieceCount++] = Cut[0];
        }
      }
    }

    for (Index = 0; Index < PieceCount; Index++) {
      UINT64  Chunk = Pieces[Index].Base & ~((UINT64)EFI_PAGE_SIZE - 1);
      UINT64  Fenced = 0;

      // Whole 2 MiB chunks where they are free, page by page only where something already holds part of one.
      while (Chunk < Pieces[Index].End) {
        UINT64                ChunkEnd = MIN (ALIGN_VALUE (Chunk + 1, SIZE_2MB), Pieces[Index].End);
        EFI_PHYSICAL_ADDRESS  Address  = Chunk;
        UINT64                Page;

        if (!EFI_ERROR (gBS->AllocatePages (AllocateAddress, EfiReservedMemoryType,
                                            EFI_SIZE_TO_PAGES (ChunkEnd - Chunk), &Address))) {
          Fenced += ChunkEnd - Chunk;
        } else {
          for (Page = Chunk; Page < ChunkEnd; Page += EFI_PAGE_SIZE) {
            Address = Page;
            if (!EFI_ERROR (gBS->AllocatePages (AllocateAddress, EfiReservedMemoryType, 1, &Address))) {
              Fenced += EFI_PAGE_SIZE;
            }
          }
        }

        Chunk = ChunkEnd;
      }

      DEBUG ((DEBUG_WARN , "UKEMEM: fenced 0x%lx bytes of 0x%lx-0x%lx (not usable DRAM in the live DT)\n",
              Fenced, Pieces[Index].Base, Pieces[Index].End));
    }
  }

  //
  // Holes: DRAM the GCD does not know yet.
  //
  HoleCount = 0;
  for (Index = 0; Index < BankCount; Index++) {
    for (Other = 0; Other < MapCount; Other++) {
      if (Map[Other].GcdMemoryType != EfiGcdMemoryTypeNonExistent) {
        continue;
      }

      Base = MAX (Banks[Index].Base, Map[Other].BaseAddress);
      End  = MIN (Banks[Index].End, Map[Other].BaseAddress + Map[Other].Length);
      if ((Base < End) && (HoleCount < MAX_RANGES)) {
        Holes[HoleCount].Base = Base;
        Holes[HoleCount].End  = End;
        HoleCount++;
      }
    }
  }

  FreePool (Map);

  LowAdded = AddMemoryWindow (
               Holes, HoleCount, ReservedRanges, ReservedCount,
               (RANGE){ 0, SIZE_4GB }, LOW_DRAM_LIMIT
               );

  // Guard the loader's live DT and initrd if either lies in the extended banks.
  Base = (UINT64)(UINTN)Fdt;
  ReservedRanges[ReservedCount++] = (RANGE){ Base, Base + FdtTotalSize (Fdt) };
  if (ReadInitrdRange (Fdt, &Base, &End) && (End > Base)) {
    ReservedRanges[ReservedCount++] = (RANGE){ Base, End };
  }

  HighAdded = AddMemoryWindow (
                Holes, HoleCount, ReservedRanges, ReservedCount,
                (RANGE){ UKE_EXTENDED_DRAM_BASE, UKE_EXTENDED_DRAM_END },
                UKE_EXTENDED_DRAM_END - UKE_EXTENDED_DRAM_BASE
                );

  DEBUG ((DEBUG_WARN, "UKEMEM: added 0x%lx low and 0x%lx extended bytes of system memory\n", LowAdded, HighAdded));
}

#define RAM_BLOCK_SIZE  512

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH          Vendor;
  EFI_DEVICE_PATH_PROTOCOL    End;
} RAM_BLOCK_DEVICE_PATH;
#pragma pack()

STATIC RAM_BLOCK_DEVICE_PATH  mDevicePath = {
  {
    { HARDWARE_DEVICE_PATH, HW_VENDOR_DP, { (UINT8)sizeof (VENDOR_DEVICE_PATH), (UINT8)(sizeof (VENDOR_DEVICE_PATH) >> 8) } },
    { 0xA9C6827C, 0x1BD8, 0x410C, { 0x88, 0x5A, 0xC4, 0x65, 0x00, 0xF7, 0xD8, 0x36 } }
  },
  { END_DEVICE_PATH_TYPE, END_ENTIRE_DEVICE_PATH_SUBTYPE, { sizeof (EFI_DEVICE_PATH_PROTOCOL), 0 } }
};

STATIC UINT8                    *mRamBase;
STATIC EFI_BLOCK_IO_MEDIA       mMedia;

STATIC
EFI_STATUS
EFIAPI
RamBlockReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
RamBlockRead (
  IN  EFI_BLOCK_IO_PROTOCOL  *This,
  IN  UINT32                 MediaId,
  IN  EFI_LBA                Lba,
  IN  UINTN                  BufferSize,
  OUT VOID                   *Buffer
  )
{
  if (Buffer == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (MediaId != mMedia.MediaId) {
    return EFI_MEDIA_CHANGED;
  }

  if ((BufferSize % RAM_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((Lba > mMedia.LastBlock) || ((BufferSize / RAM_BLOCK_SIZE) > (mMedia.LastBlock + 1 - Lba))) {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (Buffer, mRamBase + Lba * RAM_BLOCK_SIZE, BufferSize);
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
RamBlockWrite (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                 MediaId,
  IN EFI_LBA                Lba,
  IN UINTN                  BufferSize,
  IN VOID                   *Buffer
  )
{
  return EFI_WRITE_PROTECTED;
}

STATIC
EFI_STATUS
EFIAPI
RamBlockFlush (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return EFI_SUCCESS;
}

STATIC EFI_BLOCK_IO_PROTOCOL  mBlockIo = {
  EFI_BLOCK_IO_PROTOCOL_REVISION,
  &mMedia,
  RamBlockReset,
  RamBlockRead,
  RamBlockWrite,
  RamBlockFlush
};

STATIC
VOID
PublishInitrd (
  IN CONST VOID  *Fdt
  )
{
  EFI_STATUS  Status;
  UINT64      Start;
  UINT64      End;
  EFI_HANDLE  Handle;

  if (!ReadInitrdRange (Fdt, &Start, &End)) {
    DEBUG ((DEBUG_WARN, "UKEMEM: no initrd in /chosen\n"));
    return;
  }

  mMemStatus.InitrdStart = Start;
  mMemStatus.InitrdEnd   = End;
  if (End <= Start) {
    DEBUG ((DEBUG_WARN , "UKEMEM: initrd 0x%lx-0x%lx is empty\n", Start, End));
    return;
  }

  //
  // The loader's initrd range can include a DTB or bootconfig after the FAT
  // image, so its end is not necessarily sector aligned. The FAT BPB knows
  // the real volume size: drop the partial tail sector instead of refusing
  // to publish the volume.
  //
  if (((End - Start) % RAM_BLOCK_SIZE) != 0) {
    End &= ~((UINT64)RAM_BLOCK_SIZE - 1);
    DEBUG ((DEBUG_WARN , "UKEMEM: initrd end rounded to 0x%lx\n", End));
    if (End <= Start) {
      return;
    }
  }

  //
  // Add and map the initrd before any file system driver reads it; it can
  // sit outside the DT /memory ranges.
  //
  Status = gDS->AddMemorySpace (
                  EfiGcdMemoryTypeSystemMemory,
                  Start,
                  End - Start,
                  EFI_MEMORY_UC | EFI_MEMORY_WC | EFI_MEMORY_WT | EFI_MEMORY_WB
                  );
  if (!EFI_ERROR (Status)) {
    Status = gDS->SetMemorySpaceAttributes (Start, End - Start, EFI_MEMORY_WB);
    if (EFI_ERROR (Status)) {
      gDS->RemoveMemorySpace (Start, End - Start);
    }
  }

  DEBUG ((DEBUG_WARN , "UKEMEM: initrd memory 0x%lx-0x%lx %r\n", Start, End - 1, Status));

  mRamBase                = (UINT8 *)(UINTN)Start;
  mMedia.MediaId          = 1;
  mMedia.RemovableMedia   = FALSE;
  mMedia.MediaPresent     = TRUE;
  mMedia.LogicalPartition = FALSE;
  mMedia.ReadOnly         = TRUE;
  mMedia.WriteCaching     = FALSE;
  mMedia.BlockSize        = RAM_BLOCK_SIZE;
  mMedia.IoAlign          = 1;
  mMedia.LastBlock        = (End - Start) / RAM_BLOCK_SIZE - 1;

  Handle = NULL;
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &Handle,
                  &gEfiDevicePathProtocolGuid,
                  &mDevicePath,
                  &gEfiBlockIoProtocolGuid,
                  &mBlockIo,
                  NULL
                  );
  mMemStatus.InitrdPublished = EFI_ERROR (Status) ? 0 : 1;
  DEBUG ((DEBUG_WARN , "UKEMEM: initrd block device 0x%lx size 0x%lx %r\n", Start, End - Start, Status));
}

//
// The device runs under Gunyah and the hypervisor arms a virtual watchdog.
// Android's gh_virt_wdt driver disables it during probe and pets it while
// /dev/watchdog is open; XNU has no such driver, so the tablet resets about
// half a minute into the boot.  These are the same SMC calls the driver makes.
//
/**
  Copy one printable line out of the pram window into the status table.

  @param[in]  From    first byte of the line
  @param[in]  Limit   bytes that may be read from From
  @param[in]  Slots   destination capacity
**/
STATIC
VOID
CopyPanicLine (
  IN CONST UINT8  *From,
  IN UINTN         Limit,
  IN UINTN         Slots
  )
{
  UINTN  Index;

  for (Index = 0; (Index < Limit) && (Index + 1 < Slots); Index++) {
    if ((From[Index] < 0x20) || (From[Index] >= 0x7f)) {
      break;
    }

    mMemStatus.PanicLine[Index] = (CHAR8)From[Index];
  }

  mMemStatus.PanicLine[Index] = '\0';
}

/**
  Fill mMemStatus.PanicLine from the pram window the previous boot left behind.

  XNU keeps its panic text in the region this board reserves for it, and the upstream uke device record
  names reading it back as the diagnostics method: "the panic screen and last-panic line read back from
  the reserved pram log on hardware" (unixnu-docs/upstream-docs/docs/zh/devices/uke.md §诊断). Doing it
  here -- before the kernel that will overwrite the window is started -- is what makes a crash readable
  in the boot menu after a reboot, with no storage driver on the kernel side.

  Two sources, in order of preference:
    1. a line beginning with "panic(" in the first 64 KiB, which is XNU's own header;
    2. the breadcrumb this port's kernel leaves at pram + 0x1100 (UkeLastLog).
  The window is only touched when the DXE core already describes it: an unmapped read here would fault
  before anything reaches the screen.

  Two addresses, because they stopped agreeing. What XNU writes to is the `pram` node of the Apple device
  tree it is handed, and that node comes from `[payload.adt] panic_region` in the device repository
  (board.toml), which is UKE_PANIC_WINDOW_BASE below - the tail of the managed window, real DRAM that
  XNU never allocates. PcdUkePramBase (0xFF800000) is the window an earlier generator used. Reading only
  the PCD is why the b129 log said `pram find "UKELASTLOG": not present in 3584 KiB` about a panic that
  had in fact been staged: the record was written at 0x9FFE00000 and the reader looked at 0xFF800000.
  Both are tried, this port's window first, and the one that answered is named in the log.
**/
/* The two numbers now live in Include/UkePramLog.h, because the kernel's log record sits in the same
 * window and a second copy of the base/size pair is how this port has lost four rounds: the window the
 * panic reader and the log reader name must be the same one, or a record written at one address is
 * looked for at another and reads as "the kernel never wrote". */
#define UKE_PANIC_WINDOW_BASE   UKE_PRAM_WINDOW_BASE
#define UKE_PANIC_WINDOW_SIZE   UKE_PRAM_WINDOW_SIZE

/**
  Read one panic line out of a candidate pram window.

  @param[in]  Base   first byte of the window
  @param[in]  Size   bytes described for it
  @param[in]  Name   how the caller refers to it, for the log

  @retval TRUE   a panic line was found and copied into mMemStatus.PanicLine
**/
STATIC
BOOLEAN
ReadPanicAt (
  IN UINT64       Base,
  IN UINT64       Size,
  IN CONST CHAR8  *Name
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  CONST UINT8                     *Pram;
  UINTN                            Index;
  UINTN                            Scan;

  if ((Base == 0) || (Size < EFI_PAGE_SIZE)) {
    return FALSE;
  }

  Status = gDS->GetMemorySpaceDescriptor (Base, &Descriptor);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN , "UKEMEM: panic line: %a 0x%lx not described %r\n", Name, Base, Status));
    return FALSE;
  }

  Pram = (CONST UINT8 *)(UINTN)Base;
  Scan = (UINTN)MIN (Size, 0x10000u);

  //
  // Read the panic header first, before the "panic(" scan below. The port's own panic funnel
  // (uke-stage-last-panic) stores its text in exactly this header, right after it, and that text is
  // whatever the panic format string produced - "Unhandled platform error: esr 0x... far 0x..." is not a
  // line beginning with "panic(", and the byte in front of it is the last byte of eph_panic_log_len
  // rather than a newline. So the scan can never match the one panic this port actually produces.
  // Parsing the header is what puts a kernel panic into the menu and into the QR log instead of leaving
  // it on the panel for a photograph.
  //
  if (Size >= sizeof (UKE_PANIC_HEADER_PREFIX)) {
    CONST UKE_PANIC_HEADER_PREFIX  *Header = (CONST UKE_PANIC_HEADER_PREFIX *)(UINTN)Base;

    if ((Header->Magic == UKE_PANIC_MAGIC) &&
        (Header->LogOffset >= sizeof (UKE_PANIC_HEADER_PREFIX)) &&
        (Header->LogOffset < Size) &&
        (Header->LogLen != 0) &&
        (Header->LogLen <= Size - Header->LogOffset))
    {
      CopyPanicLine (Pram + Header->LogOffset, Header->LogLen, sizeof (mMemStatus.PanicLine));
      DEBUG ((DEBUG_WARN , "UKEMEM: panic line from %a 0x%lx header+0x%x: %a\n",
              Name, Base, Header->LogOffset, mMemStatus.PanicLine));
      return TRUE;
    }
  }

  for (Index = 0; Index + 7 < Scan; Index++) {
    if (((Index == 0) || (Pram[Index - 1] == '\n') || (Pram[Index - 1] == '\r')) &&
        (CompareMem ((VOID *)(Pram + Index), "panic(", 6) == 0))
    {
      CopyPanicLine (Pram + Index, Scan - Index, sizeof (mMemStatus.PanicLine));
      DEBUG ((DEBUG_WARN , "UKEMEM: panic line from %a 0x%lx+0x%lx: %a\n",
              Name, Base, (UINT64)Index, mMemStatus.PanicLine));
      return TRUE;
    }
  }

  if (0x1100 + 64 <= Size) {
    CopyPanicLine (Pram + 0x1100, 64, sizeof (mMemStatus.PanicLine));
    if (mMemStatus.PanicLine[0] != '\0') {
      DEBUG ((DEBUG_WARN , "UKEMEM: last log from %a 0x%lx+0x1100: %a\n",
              Name, Base, mMemStatus.PanicLine));
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
VOID
ReadPanicLine (
  VOID
  )
{
  //
  // This port's window first - it is the one [payload.adt] panic_region actually hands XNU - then the
  // PCD, so a board still built against the older generator keeps working.
  //
  if (ReadPanicAt (UKE_PANIC_WINDOW_BASE, UKE_PANIC_WINDOW_SIZE, "window")) {
    return;
  }
  if (ReadPanicAt (PcdGet64 (PcdUkePramBase), PcdGet64 (PcdUkePramSize), "pram")) {
    return;
  }
}

//
// How much of the kernel's snapshot reaches this log file.
//
// The limit is not about pram (the record holds 128 KiB) but about the firmware's own log: DEBUG() goes
// into Advanced Logger's 256 KiB wrapping ring, which is what AdvancedLogDxe exports as
// log/<model>-<date>.log, and the DXE phase already fills about 67 KiB of it. Printing the whole record
// would push the early boot evidence -- the memory map, the device tree, the driver loads -- out of the
// ring it is meant to preserve, and each line also costs a panel write (~13 ms per line measured on
// log/uke-20190100-000202.log). 16 KiB is roughly 250 kernel lines, which is ten times a panel screen
// and far more than the point at which this port's kernels have stopped dying. Raise it here when a
// round needs more; the kernel keeps writing all 128 KiB either way, so no kernel rebuild is involved.
//
#define UKE_LOG_PRINT_MAX   (16 * 1024)
#define UKE_LOG_LINE_CHARS  240

STATIC
UINT32
ReadRecordWord (
  IN UINT64  Address
  )
{
  return *(volatile UINT32 *)(UINTN)Address;
}

/**
  Print a slot's header line, whether or not it is usable, so a reader of the log can tell "the kernel
  never wrote" (all zeros) from "it wrote something this reader does not understand" (a magic it does
  not know) from "a reset landed in the middle of the copy" (Commit cleared).
**/
STATIC
BOOLEAN
SlotIsComplete (
  IN  UINT64                 Address,
  IN  CONST UINTN            Slot,
  IN  UKE_LOG_RECORD_HEADER  *Header
  )
{
  CopyMem (Header, (VOID *)(UINTN)Address, sizeof (*Header));

  if (Header->Magic != UKE_LOG_MAGIC) {
    DEBUG ((DEBUG_WARN, "UKELOG: slot %u at 0x%lx rejected: magic 0x%x\n", (UINT32)Slot, Address, Header->Magic));
    return FALSE;
  }

  if (Header->Version != UKE_LOG_VERSION) {
    DEBUG ((DEBUG_WARN, "UKELOG: slot %u at 0x%lx rejected: version %u, this reader knows %u\n",
            (UINT32)Slot, Address, Header->Version, (UINT32)UKE_LOG_VERSION));
    return FALSE;
  }

  if (Header->Commit != UKE_LOG_COMMIT) {
    DEBUG ((DEBUG_WARN, "UKELOG: slot %u at 0x%lx rejected: commit 0x%x (a reset landed in the copy)\n",
            (UINT32)Slot, Address, Header->Commit));
    return FALSE;
  }

  if ((Header->Length == 0) || (Header->Length > Header->Capacity) ||
      (Header->Capacity > UKE_LOG_TEXT_CAPACITY))
  {
    DEBUG ((DEBUG_WARN, "UKELOG: slot %u at 0x%lx rejected: len %u cap %u, slot capacity is %u\n",
            (UINT32)Slot, Address, Header->Length, Header->Capacity, UKE_LOG_TEXT_CAPACITY));
    return FALSE;
  }

  return TRUE;
}

STATIC
VOID
PrintRecordText (
  IN CONST UINT8  *Text,
  IN UINTN         Length
  )
{
  CHAR8  Line[UKE_LOG_LINE_CHARS + 1];
  UINTN  Index;
  UINTN  Chars = 0;
  UINTN  Lines = 0;

  for (Index = 0; Index < Length; Index++) {
    UINT8  Byte = Text[Index];

    if (Byte == '\n') {
      Line[Chars] = '\0';
      DEBUG ((DEBUG_WARN, "UKELOG: %a\n", Line));
      Lines++;
      Chars = 0;
      continue;
    }

    Line[Chars++] = ((Byte >= 0x20) && (Byte < 0x7f)) ? (CHAR8)Byte : (CHAR8)'.';
    if (Chars == UKE_LOG_LINE_CHARS) {
      Line[Chars] = '\0';
      DEBUG ((DEBUG_WARN, "UKELOG: %a\n", Line));
      Lines++;
      Chars = 0;
    }
  }

  if (Chars != 0) {
    Line[Chars] = '\0';
    DEBUG ((DEBUG_WARN, "UKELOG: %a\n", Line));
    Lines++;
  }

  DEBUG ((DEBUG_WARN, "UKELOG: end of record, %u lines\n", (UINT32)Lines));
}

/**
  Print the kernel's log snapshot from the pram window.

  The kernel (package/UkeLastLog.c) copies the newest bytes of its message buffer into one of the two
  slots in this window every second and on the way into panic(). Nothing here writes: this runs before
  the kernel that will overwrite the window is started, which is the whole point - the previous boot's
  log becomes text in this boot's firmware log, with no photograph and no storage driver.

  Every line carries the UKELOG: prefix, so `grep UKELOG: log/<model>-<date>.log` yields the kernel's
  log and nothing else.
**/
STATIC
VOID
ReadKernelLogRecord (
  VOID
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  UKE_LOG_RECORD_HEADER            Header;
  UKE_LOG_RECORD_HEADER            Best;
  BOOLEAN                          Found = FALSE;
  UINT64                           BestAddress = 0;
  UINTN                            BestSlot = 0;
  UINT64                           Address;
  UINTN                            Slot;
  UINTN                            Shown;
  UINTN                            Dropped;
  CONST UINT8                      *Text;

  //
  // Only touch the window when the DXE core knows it: an unmapped read here would fault before
  // anything reaches the log. The arena is inside the same run as the panic region, so one check on
  // the window covers it.
  //
  Status = gDS->GetMemorySpaceDescriptor (UKE_PRAM_WINDOW_BASE, &Descriptor);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "UKELOG: window 0x%lx not described %r\n", UKE_PRAM_WINDOW_BASE, Status));
    return;
  }

  for (Slot = 0; Slot < UKE_LOG_SLOTS; Slot++) {
    Address = UKE_PRAM_WINDOW_BASE + UKE_LOG_ARENA_OFFSET + Slot * UKE_LOG_SLOT_BYTES;
    if (!SlotIsComplete (Address, Slot, &Header)) {
      continue;
    }

    if (!Found || (Header.Sequence > Best.Sequence)) {
      CopyMem (&Best, &Header, sizeof (Best));
      Found       = TRUE;
      BestAddress = Address;
      BestSlot    = Slot;
    }
  }

  if (!Found) {
    //
    // One line, with the raw words a reviewer needs to tell the three cases apart. panic-magic is the
    // first word of the window: 0x46554e4b ('FUNK') means the previous boot panicked and XNU owns the
    // window, 0 means it did not.
    //
    DEBUG ((
      DEBUG_WARN,
      "UKELOG: no record at 0x%lx (slot magics 0x%x/0x%x, commits 0x%x/0x%x, panic-magic 0x%x)\n",
      UKE_PRAM_WINDOW_BASE + UKE_LOG_ARENA_OFFSET,
      ReadRecordWord (UKE_PRAM_WINDOW_BASE + UKE_LOG_ARENA_OFFSET),
      ReadRecordWord (UKE_PRAM_WINDOW_BASE + UKE_LOG_ARENA_OFFSET + UKE_LOG_SLOT_BYTES),
      ReadRecordWord (UKE_PRAM_WINDOW_BASE + UKE_LOG_ARENA_OFFSET + 0x14),
      ReadRecordWord (UKE_PRAM_WINDOW_BASE + UKE_LOG_ARENA_OFFSET + UKE_LOG_SLOT_BYTES + 0x14),
      ReadRecordWord (UKE_PRAM_WINDOW_BASE)
      ));
    return;
  }

  DEBUG ((
    DEBUG_WARN,
    "UKELOG: record 0x%lx slot %u seq %u len %u cap %u flags 0x%x panic-magic 0x%x\n",
    BestAddress,
    (UINT32)BestSlot,
    Best.Sequence,
    Best.Length,
    Best.Capacity,
    Best.Flags,
    ReadRecordWord (UKE_PRAM_WINDOW_BASE)
    ));

  //
  // The newest bytes, because that is where the machine stopped. The window's first line is usually a
  // fragment (the snapshot starts mid-line), so start after the first newline in it.
  //
  Text    = (CONST UINT8 *)(UINTN)BestAddress + sizeof (Best);
  Shown   = (Best.Length > UKE_LOG_PRINT_MAX) ? UKE_LOG_PRINT_MAX : Best.Length;
  Dropped = Best.Length - Shown;
  Text   += Dropped;
  while ((Shown != 0) && (Text[0] != '\n')) {
    Text++;
    Shown--;
  }
  if (Shown != 0) {
    Text++;
    Shown--;
  }

  DEBUG ((DEBUG_WARN, "UKELOG: newest %u of %u bytes, %u older bytes not shown\n",
          (UINT32)Shown, Best.Length, (UINT32)Dropped));

  PrintRecordText (Text, Shown);
}

STATIC
CONST CHAR8 *
CrashEcName (
  IN UINT32  Ec
  )
{
  switch (Ec) {
    case 0x00: return "unknown";
    case 0x07: return "sve-fp trap";
    case 0x0E: return "illegal state";
    case 0x15: return "svc64";
    case 0x16: return "hvc64";
    case 0x17: return "smc64";
    case 0x18: return "svc32";
    case 0x20: return "instr abort, lower EL";
    case 0x21: return "instr abort, same EL";
    case 0x22: return "pc alignment";
    case 0x24: return "data abort, lower EL";
    case 0x25: return "data abort, same EL";
    case 0x26: return "sp alignment";
    case 0x2C: return "fp trap";
    case 0x30: return "breakpoint, lower EL";
    case 0x31: return "breakpoint, same EL";
    case 0x32: return "step, lower EL";
    case 0x33: return "step, same EL";
    case 0x34: return "watchpoint, lower EL";
    case 0x35: return "watchpoint, same EL";
    case 0x38: return "bkpt32";
    case 0x3C: return "brk";
    case 0x2F: return "serror";
    default:   return "not decoded";
  }
}

/**
  Print the firmware exception the previous boot recorded, and turn it into the menu line.

  The writer is the AArch64 exception handler itself
  (Resources/MuPatches/Cpu-Exception-Persist.patch): it stores vector, exception type,
  ESR/EC/IL, FAR, ELR, SP, LR, FP, X0, image base/offset and the faulting image name in
  the pram window at "Log Buffer" + 0x400, where a reset cannot reach it. This is the
  other half of that: a human reads it - in full here, in one line in the boot menu.

  Why it matters: the hand-off failure this firmware produces leaves the tablet stuck with
  a single XNU line on the console and the power key dead, so the only way out is a long
  press, which loses every buffer. UkeHandoffDxe resets instead now, and this is what the
  next boot shows for it.

  Nothing here is fatal: an absent, invalid or older-layout record is reported and ignored.
**/
STATIC
VOID
ReadCrashRecord (
  VOID
  )
{
  UKE_PERSIST_BLOCK  *Block;
  UKE_PERSIST_CRASH  *Crash;
  UINT32             Ec;
  UINT32             Seq;

  Block = UkePersistBlock ();
  Crash = UkePersistCrash ();

  //
  // The slot is only meaningful inside a stage-log block this firmware wrote. Without
  // that gate a board whose DRAM at this address is junk would have a 1-in-4-billion
  // chance of decoding a random 0x4B524355 as a crash on every boot.
  //
  if (Block->Magic != UKE_PERSIST_MAGIC) {
    return;
  }

  if (!UkePersistCrashValid (Crash)) {
    if (Crash->Magic != 0) {
      DEBUG ((
        DEBUG_ERROR,
        "UKEMEM: crash record at pram+0x%x is not usable (magic 0x%08x version %u size 0x%x)\n",
        UKE_PERSIST_CRASH_OFFSET,
        Crash->Magic,
        Crash->Version,
        Crash->Size
        ));
    }

    return;
  }

  Ec  = Crash->EsrEc & 0x3F;
  Seq = Crash->Vector;

  DEBUG ((DEBUG_WARN , "UKEMEM: PREVIOUS BOOT EXCEPTION (pram+0x%x, boot %u, crash #%u)\n", UKE_PERSIST_CRASH_OFFSET, Crash->Boot, Block->Crashes));
  DEBUG ((
    DEBUG_ERROR,
    "UKEMEM:   vector %u (%a), ESR 0x%016lx: EC 0x%02x %a, IL %u, ISS 0x%06x\n",
    Seq,
    Crash->Type,
    Crash->Esr,
    Ec,
    CrashEcName (Ec),
    Crash->EsrIl,
    (UINT32)(Crash->Esr & 0x1FFFFFF)
    ));
  DEBUG ((
    DEBUG_ERROR,
    "UKEMEM:   ELR 0x%016lx  FAR 0x%016lx  SPSR 0x%016lx\n",
    Crash->Elr,
    Crash->Far,
    Crash->Spsr
    ));
  DEBUG ((
    DEBUG_ERROR,
    "UKEMEM:   SP 0x%016lx  LR 0x%016lx  FP 0x%016lx  X0 0x%016lx\n",
    Crash->Sp,
    Crash->Lr,
    Crash->Fp,
    Crash->X0
    ));
  if (Crash->ImageBase != 0) {
    DEBUG ((
      DEBUG_ERROR,
      "UKEMEM:   image %a+0x%lx (base 0x%lx), %u name bytes\n",
      Crash->Image,
      (UINTN)Crash->ImageOffset,
      (UINTN)Crash->ImageBase,
      Crash->NameChars
      ));
  } else {
    DEBUG ((DEBUG_WARN , "UKEMEM:   image unknown (no PE/COFF image claims ELR)\n"));
  }

  //
  // The menu shows one line, and its own panic line is where a device driver's diagnosis
  // already lands (UniXNUPkg/UniXNULib/Main.c:135-137, "last panic: %a"). Put the
  // exception there while the ECC/ELR/FAR numbers still fit: this is the line the user
  // reads on the panel without any tool. A previous XNU panic is still printed above.
  //
  AsciiSPrint (
    mMemStatus.PanicLine,
    sizeof (mMemStatus.PanicLine),
    "%a ec=%02x elr=%016lx far=%016lx %a",
    Crash->Type,
    Ec,
    Crash->Elr,
    Crash->Far,
    (Crash->ImageBase != 0) ? Crash->Image : "?"
    );

  DEBUG ((DEBUG_WARN , "UKEMEM: menu line: last panic: %a\n", mMemStatus.PanicLine));
}

/**
  Read one boot stamp, print what the previous boot left, and stamp this boot over it.

  The stamp's addresses and tags live in Include/UkePramLog.h, one owner for the window geometry: the
  page below the window is the only probe that can still answer "did DRAM survive" when the window
  itself comes back empty, and a second copy of these constants is how this port has lost rounds.

  Each page is claimed with AllocateAddress before the write. The firmware's own allocator covers this
  whole gibibyte as conventional memory, so a stamp dropped into a page it hands out later would
  corrupt a pool header - and a failed claim is printed instead of being written through.

  @param[in]  Address  stamp slot, page aligned
  @param[in]  Tag      the slot's own prefix, e.g. "UKEMARK0-"
  @param[in]  Name     how the log refers to it
  @param[in]  Suffix   "" or "-NO": the kernel slot is rewritten as "-YES" at ExitBootServices
**/
STATIC
VOID
ProbeOne (
  IN UINT64       Address,
  IN CONST CHAR8  *Tag,
  IN CONST CHAR8  *Name,
  IN CONST CHAR8  *Suffix
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  UINT8                            *Slot;
  CHAR8                            Previous[UKE_PRAM_STAMP_BYTES + 1];
  CHAR8                            Written[UKE_PRAM_STAMP_BYTES + 1];
  UINTN                            Index;
  UINT32                           Count;

  //
  // No AllocatePages here any more: the slots are Reserved in MemoryMapLib (Uke Boot Stamps / Uke Pram
  // Window), so they are not in the allocator's pool and claiming them again would fail. All that is
  // still required is that the page is described - an unmapped store here would fault before any log
  // line exists - and its GCD type is printed because "reserved" is the whole point of the change.
  //
  Status = gDS->GetMemorySpaceDescriptor (Address & ~(UINT64)(EFI_PAGE_SIZE - 1), &Descriptor);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "UKEMARK: %a 0x%lx not described %r\n", Name, Address, Status));
    return;
  }

  DEBUG ((DEBUG_WARN, "UKEMARK: %a 0x%lx gcd type %u (1 = reserved, 4 = system memory)\n", Name, Address, (UINT32)Descriptor.GcdMemoryType));
  Slot  = (UINT8 *)(UINTN)Address;
  Count = UkeStampCount (Slot, Tag, Previous);
  DEBUG ((
    DEBUG_WARN,
    "UKEMARK: %a 0x%lx was \"%a\" (count %u), raw %02x %02x %02x %02x %02x %02x %02x %02x\n",
    Name,
    Address,
    Previous,
    Count,
    Slot[0], Slot[1], Slot[2], Slot[3], Slot[4], Slot[5], Slot[6], Slot[7]
    ));

  UkeStampWrite (Slot, Tag, Count + 1, Suffix);
  for (Index = 0; Index < UKE_PRAM_STAMP_BYTES; Index++) {
    Written[Index] = (CHAR8)(((Slot[Index] >= 0x20) && (Slot[Index] < 0x7f)) ? Slot[Index] : '.');
  }

  Written[UKE_PRAM_STAMP_BYTES] = '\0';
  DEBUG ((DEBUG_WARN, "UKEMARK: %a 0x%lx wrote \"%a\"\n", Name, Address, Written));
}

/**
  Stamp all three slots for this boot. What the next boot can conclude from them is written up once,
  above UKE_PRAM_STAMP_BELOW in Include/UkePramLog.h.
**/
STATIC
VOID
ProbeBootMemory (
  VOID
  )
{
  //
  // The kernel slot is stamped twice: "NO" here, and "YES" at ExitBootServices (UkeHandoffDxe), which
  // is the only firmware code that runs between the menu's decision and the kernel's first
  // instruction. The suffix is what separates "the payload was never started" from "it was started and
  // died before touching the window" without a photograph of the panel.
  //
  ProbeOne (UKE_PRAM_STAMP_BELOW, UKE_PRAM_STAMP_BELOW_TAG, "below the window", "");
  ProbeOne (UKE_PRAM_STAMP_INSIDE, UKE_PRAM_STAMP_INSIDE_TAG, "inside the window", "");
  ProbeOne (UKE_PRAM_STAMP_KERNEL, UKE_PRAM_STAMP_KERNEL_TAG, "kernel launch", "-NO");
}

STATIC
VOID
UkeScmCall (
  IN  UINT64  A0,
  IN  UINT64  A1,
  IN  UINT64  A2,
  OUT UINT64  *R0,
  OUT UINT64  *R1
  )
{
  register UINT64 X0 __asm ("x0") = A0;
  register UINT64 X1 __asm ("x1") = A1;
  register UINT64 X2 __asm ("x2") = A2;
  register UINT64 X3 __asm ("x3") = 0;
  register UINT64 X4 __asm ("x4") = 0;
  register UINT64 X5 __asm ("x5") = 0;
  register UINT64 X6 __asm ("x6") = 0;
  register UINT64 X7 __asm ("x7") = 0;

  __asm__ volatile (
    "smc #0"
    : "+r" (X0), "+r" (X1)
    : "r" (X2), "r" (X3), "r" (X4), "r" (X5), "r" (X6), "r" (X7)
    : "memory"
    );

  *R0 = X0;
  *R1 = X1;
}

/**
  Write a fixed string into the pram window, from firmware only, as late as possible.

  This is the channel test that does not involve the kernel: the marker is written in the ExitBootServices
  notification, i.e. after every reader in this boot has already looked, so the next boot's dump at ~25 s
  that shows it can only have read it from the previous boot. Warm reset (Gunyah watchdog) keeps DRAM; a
  long press probably does not, which is exactly the difference this answers.
**/
STATIC
VOID
UkeWritePramMarker (
  VOID
  )
{
  UINT8  *Window = (UINT8 *)(UINTN)PcdGet64 (PcdUkePramBase);
  CONST CHAR8  *Marker = "UKEMARK-FW 0xff800000+0x2000 written at hand-off";
  UINTN  Index;

  if (PcdGet64 (PcdUkePramSize) <= 0x2000 + 64) {
    return;
  }

  for (Index = 0; (Marker[Index] != '\0') && (Index < 63); Index++) {
    Window[0x2000 + Index] = (UINT8)Marker[Index];
  }

  Window[0x2000 + Index] = 0;
  __asm__ volatile ("dsb sy" ::: "memory");
  DEBUG ((DEBUG_WARN, "UKEMARK: firmware marker written at 0x%lx+0x2000 at hand-off\n",
    PcdGet64 (PcdUkePramBase)));
}

STATIC
VOID
UkeRereadStamps (
  VOID
  );

STATIC
VOID
EFIAPI
UkeRereadStampsNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UkeRereadStamps ();
  UkeWritePramMarker ();
}

/**
  Print the kernel's boot-mark page, one line per non-empty slot.

  The kernel writes a short stage name into 0x9FFDFD000 + slot * 0x40 as it passes arm_init, the console,
  IOKit lockdown, bsd_autoconf's entry and return, and the first CPU coming online (see uke_mark() in
  package/UkeLastLog.c). Each stage owns its own slot, so a boot that dies in AppleImage4 leaves the
  earlier marks in place: the last non-empty slot IS the stage the previous boot reached. That is the
  answer a photograph of the panel was being used for, without the photograph - and it does not depend
  on the pram window being the right address, which is still an open question.
**/
STATIC
VOID
ReadKernelMarks (
  VOID
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  CONST UINT8                     *Page;
  UINT32                           Slot;
  UINT32                           Found;

  Status = gDS->GetMemorySpaceDescriptor (UKE_PRAM_STAMP_KERNEL, &Descriptor);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "UKEMARK: boot marks page 0x%lx not described %r\n", UKE_PRAM_STAMP_KERNEL, Status));
    return;
  }

  Page  = (CONST UINT8 *)(UINTN)UKE_PRAM_STAMP_KERNEL;
  Found = 0;
  for (Slot = 0; Slot < 8; Slot++) {
    CHAR8        Text[UKE_PRAM_STAMP_BYTES + 1];
    CONST UINT8  *At = Page + 0x100u + (UINTN)Slot * UKE_PRAM_STAMP_BYTES;
    UINTN        Index;
    BOOLEAN      Printable = FALSE;

    for (Index = 0; Index < UKE_PRAM_STAMP_BYTES; Index++) {
      UINT8 Byte = At[Index];

      Text[Index] = (CHAR8)(((Byte >= 0x20) && (Byte < 0x7f)) ? Byte : '.');
      if ((Byte >= 0x20) && (Byte < 0x7f)) {
        Printable = TRUE;
      }
    }

    Text[UKE_PRAM_STAMP_BYTES] = '\0';
    //
    // A slot holding the firmware's own stamp (UKEMARK2-<n>-NO/YES) is skipped: that is this job's
    // bookkeeping, not a kernel stage.
    //
    if (!Printable || (CompareMem (At, UKE_PRAM_STAMP_KERNEL_TAG, 9) == 0)) {
      continue;
    }

    DEBUG ((DEBUG_WARN, "UKEMARK: kernel mark slot %u: \"%a\"\n", Slot, Text));
    Found++;
  }

  if (Found == 0) {
    DEBUG ((DEBUG_WARN, "UKEMARK: no kernel boot marks in 0x%lx (the kernel wrote nothing this boot)\n",
      UKE_PRAM_STAMP_KERNEL));
  } else {
    DEBUG ((DEBUG_WARN, "UKEMARK: %u kernel boot mark(s); the highest one is the last stage reached\n", Found));
  }
}

/**
  Read and write the redistributor SGI frame from the firmware, right before the kernel is started.

  Why: the kernel now reaches its own interrupt-controller setup and dies on the first store to
  GICR_IGROUPR0 (PA 0x17190080) with a synchronous external abort (esr 0x96000010, DFSC 0x10), while
  this job's boot already ran ArmGicV3Dxe against the same addresses (PalawanPkg.dsc.inc sets
  PcdGicDistributorBase 0x17100000 and PcdGicRedistributorsBase 0x17180000) without a fault. So either
  the frame answers here and the kernel's failure is about how *it* reaches it, or this probe faults
  too and the address/stride is wrong for everybody. Neither answer can be inferred from a photograph,
  so the firmware asks the hardware itself and writes the values into its own log.

  Read-only for the distributor; the only write is the one the kernel dies on, restored immediately.
**/
STATIC
VOID
ProbeInterruptController (
  VOID
  )
{
  UINT32  index;
  UINT32  ctlr;
  UINT32  pidr2;
  UINT32  waker;
  UINT32  igroupr;
  UINT32  isenabler;
  UINT64  typer;

  ctlr  = MmioRead32 (0x17100000u + 0x0000u);
  pidr2 = MmioRead32 (0x17100000u + 0xFFE8u);
  DEBUG ((
    DEBUG_WARN,
    "UKEGPIO: gicd 0x17100000 ctlr 0x%x pidr2 0x%x (arch %u), gicr window 0x17180000+0x200000\n",
    ctlr,
    pidr2,
    (pidr2 >> 4) & 0xfu
    ));

  for (index = 0; index < 8; index++) {
    UINT64  base = 0x17180000ull + (UINT64)index * 0x40000ull;

    typer = MmioRead64 ((UINTN)base + 0x0008u);
    waker = MmioRead32 ((UINTN)base + 0x0014u);
    DEBUG ((
      DEBUG_WARN,
      "UKEGPIO: rd%u 0x%lx typer 0x%lx (aff 0x%lx last %u vlpis %u) waker 0x%x\n",
      index,
      base,
      typer,
      typer >> 32,
      (UINT32)((typer & (1ull << 4)) ? 1u : 0u),
      (UINT32)((typer & (1ull << 1)) ? 1u : 0u),
      waker
      ));
    if ((typer & (1ull << 4)) != 0) {
      break;
    }
  }

  //
  // The two SGI-frame registers the kernel's timer setup needs. IGROUPR0 is the one it dies on, so the
  // value is put back exactly as it was found; ISENABLER0 is only read (setting a bit would ask for an
  // interrupt this firmware has no handler for).
  //
  igroupr   = MmioRead32 (0x17190080u);
  isenabler = MmioRead32 (0x17190100u);
  DEBUG ((DEBUG_WARN, "UKEGPIO: sgi frame read ok: igroupr0 0x%x isenabler0 0x%x\n", igroupr, isenabler));
  MmioWrite32 (0x17190080u, 0xFFFFFFFFu);
  {
    UINT32  readback = MmioRead32 (0x17190080u);

    DEBUG ((DEBUG_WARN, "UKEGPIO: sgi frame write ok: igroupr0 wrote 0x%x read 0x%x\n", 0xFFFFFFFFu, readback));
  }

  MmioWrite32 (0x17190080u, igroupr);
  DEBUG ((DEBUG_WARN, "UKEGPIO: sgi frame restored to 0x%x\n", MmioRead32 (0x17190080u)));
}

/**
  Re-read the two probe stamps at ExitBootServices and log them unchanged.

  The stamps a boot writes at 10.5 s have come back as all zeroes (not the previous boot's bytes) after a
  warm reboot, which means something erases that part of DRAM; the reader cannot tell whether the erase
  happens later in the boot that writes them, or in the next boot before this driver runs. Reading the
  same page here - the last firmware code before the kernel - splits those two cases without a kernel
  change: a stamp still present here was erased by the next boot or by the kernel, a stamp already gone
  was erased between 10.5 s and hand-off.
**/
STATIC
VOID
UkeRereadStamps (
  VOID
  )
{
  UINT64  Slots[2];
  UINT32  Index;

  Slots[0] = UKE_PRAM_STAMP_BELOW;
  Slots[1] = UKE_PRAM_STAMP_INSIDE;
  for (Index = 0; Index < 2; Index++) {
    CONST UINT8  *At = (CONST UINT8 *)(UINTN)Slots[Index];
    CHAR8        Text[UKE_PRAM_STAMP_BYTES + 1];
    UINTN        Byte;

    for (Byte = 0; Byte < UKE_PRAM_STAMP_BYTES; Byte++) {
      Text[Byte] = (CHAR8)(((At[Byte] >= 0x20) && (At[Byte] < 0x7f)) ? At[Byte] : '.');
    }

    Text[UKE_PRAM_STAMP_BYTES] = '\0';
    DEBUG ((DEBUG_WARN, "UKEMARK: at hand-off 0x%lx holds \"%a\"\n", Slots[Index], Text));
  }
}

EFI_STATUS
EFIAPI
UkeBootMemoryDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_HOB_GUID_TYPE  *Hob;
  UINT64             Dtb;
  UINT64             Scm0;
  UINT64             Scm1;
  EFI_STATUS         Status;

  UkeScmCall (0x86000008, 0xffff, 30000, &Scm0, &Scm1);
  DEBUG ((DEBUG_WARN , "UKEMEM: gunyah wdt time    0x%lx/0x%lx\n", Scm0, Scm1));
  //
  // Keep the Gunyah virtual watchdog instead of disabling it. Why this round needs it: a kernel that
  // panics before an IOPlatformExpert exists cannot restart itself (PEHaltRestartInternal returns -1),
  // and the only way out is a long press - which drops DRAM and with it the pram record holding the
  // panic text we are after. With the watchdog left armed, Gunyah resets the VM when the guest stops
  // petting it, and a VM reset keeps DRAM powered: the next boot then reads the panic out of pram.
  // The firmware phase itself is shorter than the minimum the watchdog accepts, and UkeProgressDxe
  // already pets it, so leaving it on is safe; if this turns out to reset during the menu, revert here.
  if (PcdGetBool (PcdUkeKeepGunyahWatchdog)) {
    //
    // Arm it explicitly. Simply skipping the disable was not enough (round b192: a hung kernel was never
    // reset), which says the watchdog is not enabled by default - the disable call was configuring a
    // watchdog that something else had already turned on, or turning on a default. So: parameter 1 with a
    // 65 s timeout, which is longer than this firmware needs from power-on to the hand-off (~33 s) so the
    // menu cannot be cut short, and short enough that a hung kernel is recycled while its DRAM survives.
    //
    UkeScmCall (0x86000005, 1, 65000, &Scm0, &Scm1);
    DEBUG ((DEBUG_WARN , "UKEMEM: gunyah wdt arm(1,65000) 0x%lx/0x%lx\n", Scm0, Scm1));
    UkeScmCall (0x86000007, 0, 0, &Scm0, &Scm1);
    DEBUG ((DEBUG_WARN , "UKEMEM: gunyah wdt pet 0x%lx/0x%lx\n", Scm0, Scm1));
    UkeScmCall (0x86000008, 0xffff, 30000, &Scm0, &Scm1);
    DEBUG ((DEBUG_WARN , "UKEMEM: gunyah wdt time after arm 0x%lx/0x%lx\n", Scm0, Scm1));
  } else {
    UkeScmCall (0x86000005, 2, 0, &Scm0, &Scm1);
    DEBUG ((DEBUG_WARN , "UKEMEM: gunyah wdt disable 0x%lx/0x%lx\n", Scm0, Scm1));
  }
  UkeScmCall (0x86000007, 0, 0, &Scm0, &Scm1);
  DEBUG ((DEBUG_WARN , "UKEMEM: gunyah wdt pet     0x%lx/0x%lx\n", Scm0, Scm1));

  ZeroMem (&mMemStatus, sizeof (mMemStatus));
  mMemStatus.Magic   = UKE_MEM_STATUS_MAGIC;
  mMemStatus.Version = UKE_MEM_STATUS_VERSION;
  //
  // Fill the panic line before publishing, so the menu shows it even when a later step in this
  // function returns early.
  //
  ReadPanicLine ();
  //
  // Then the kernel's *log* record, from the same window but its own area: a snapshot the kernel takes
  // every second and on the way into panic(), so its text lands in this boot's firmware log even when
  // the previous kernel died without panicking, and even when it died before any driver existed.
  // Kept separate from the panic line on purpose - "the last words" and "the last words before a
  // panic" are different questions, and a reader that cannot tell a log snapshot from a panic presents
  // a random kernel line as a panic. It prints one diagnostic line when no record was left.
  //
  ReadKernelLogRecord ();
  //
  // Then the firmware's own crash record, which wins the single menu line when there is
  // one: a UEFI exception is newer evidence than a kernel panic log that may be from an
  // earlier boot, and its full dump goes to the panel right here.
  //
  ReadCrashRecord ();
  //
  // Last, so it cannot disturb any of the three readers above, and on every boot that gets this far:
  // the stamps are what the *next* boot reads to tell a lost DRAM from a window the kernel zeroed.
  //
  //
  // The kernel's stage ladder from the boot that just ended, read before this job stamps the same page.
  //
  ReadKernelMarks ();
  ProbeBootMemory ();
  //
  // And re-read the same two slots at ExitBootServices, the last firmware code before the kernel: that
  // is what separates "erased later in this boot" from "erased by the next boot before this driver ran".
  //
  {
    EFI_EVENT  ExitBoot;
    EFI_STATUS HookStatus;

    HookStatus = gBS->CreateEventEx (
                       EVT_NOTIFY_SIGNAL,
                       TPL_CALLBACK,
                       UkeRereadStampsNotify,
                       NULL,
                       &gEfiEventExitBootServicesGuid,
                       &ExitBoot
                       );
    DEBUG ((DEBUG_WARN, "UKEMARK: hand-off stamp re-read %a\n",
      EFI_ERROR (HookStatus) ? "cannot be armed" : "armed"));
  }
  //
  // Same idea for the interrupt controller: this firmware's own GIC driver ran against these addresses
  // hours-of-boot earlier without faulting, and the kernel dies on the SGI frame. Ask the hardware from
  // here so the next round has both sides of that comparison.
  //
  ProbeInterruptController ();
  Status = gBS->InstallConfigurationTable (&gUkeMemStatusGuid, &mMemStatus);
  DEBUG ((DEBUG_WARN , "UKEMEM: status table %r\n", Status));

  Hob = GetFirstGuidHob (&gSiliciumEntryArgHobGuid);
  if (Hob == NULL) {
    DEBUG ((DEBUG_WARN , "UKEMEM: no entry argument HOB\n"));
    return EFI_SUCCESS;
  }

  Dtb = *(UINT64 *)GET_GUID_HOB_DATA (Hob);
  if ((Dtb == 0) || ((Dtb & 3) != 0) || (FdtCheckHeader ((VOID *)(UINTN)Dtb) != 0)) {
    DEBUG ((DEBUG_WARN , "UKEMEM: x0 0x%lx is not a device tree\n", Dtb));
    return EFI_SUCCESS;
  }

  mMemStatus.DtbSource = UKE_MEM_DTB_HOB;
  mMemStatus.Dtb       = Dtb;
  mMemStatus.DtbSize   = (UINT32)FdtTotalSize ((VOID *)(UINTN)Dtb);
  DEBUG ((DEBUG_WARN , "UKEMEM: device tree at 0x%lx, %u bytes, source %u\n", Dtb, (UINT32)mMemStatus.DtbSize, mMemStatus.DtbSource));

  AddMemory ((VOID *)(UINTN)Dtb);
  PublishInitrd ((VOID *)(UINTN)Dtb);
  return EFI_SUCCESS;
}
