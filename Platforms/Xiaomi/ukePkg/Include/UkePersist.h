/** @file
  A tiny stage log in DRAM that survives a reset, plus one slot for a firmware crash.

  Every device round so far ended the same way: the panel shows something, then it
  goes black, and there is no way to tell whether the firmware died, the display
  clock was repowered by a vendor driver, or the boot actually continued into the
  kernel. This header gives the board's own drivers one place to record "I got this
  far", in memory that nothing else uses and that is not cleared by a reset, so the
  *next* boot can print it before the display is at risk.

  The window is "Log Buffer" in Library/MemoryMapLib (0xA7605000, 32 KiB, ours).

  Layout (offsets from UKE_PERSIST_BASE):

    0x000  UKE_PERSIST_BLOCK       header + stage ring, 0x40 + 32 * 16 = 0x240 bytes
    0x400  UKE_PERSIST_CRASH       the last firmware exception, 0xC0 bytes

  The stage ring is append-only and stays exactly where it was: a value already in
  DRAM belongs to the previous boot and has to remain readable, and the slot at
  0x400 is far enough above the ring that neither can overwrite the other.

  UKE_PERSIST_CRASH is written by the AArch64 exception path itself
  (Resources/MuPatches/Cpu-Exception-Persist.patch patches
  UefiCpuPkg/Library/CpuExceptionHandlerLib/AArch64/CpuExceptionHandlerLib.c,
  DumpCpuContext ()), which cannot include this header: it is upstream code in a
  submodule and is also built for other devices. The struct below is therefore
  duplicated there field for field, and Magic/Version/Size let a reader detect a
  mismatch instead of misreading it.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef UKE_PERSIST_H_
#define UKE_PERSIST_H_

#include <Uefi.h>
#include <Library/BaseLib.h>

/* "Log Buffer" in Library/MemoryMapLib: 0xA7605000, 32 KiB, RtData, ours, mapped
 * write-back and marked execute-never. The FD-Reserved page at 0xA7000000 was the first
 * choice, but two rounds died on a synchronous exception whose reported address,
 * 0xA700DFAC, sits inside that page - so this record keeps clear of it. */
#define UKE_PERSIST_BASE      0xA7605000ULL
#define UKE_PERSIST_MAGIC     0x314B4555U /* "UEK1" */
#define UKE_PERSIST_RECORDS   32
#define UKE_PERSIST_HEADER    0x40
/* 1: six-word header (a stale block of this layout is still in DRAM on a board that
 *    booted an image from before Flags/Crashes existed);
 * 2: Flags and Crashes added, so the stage ring starts 8 bytes later. A version-1
 *    block is reported as unreadable instead of being decoded with the wrong stride. */
#define UKE_PERSIST_VERSION   2

//
// Stage identifiers. Keep them append-only: a value already in DRAM belongs to the
// previous boot and has to stay readable.
//
#define UKE_STAGE_PROGRESS_ENTRY    1
#define UKE_STAGE_PROGRESS_READY    2  /* heartbeat driver finished its entry */
#define UKE_STAGE_LOG_ENTRY         3
#define UKE_STAGE_LOG_READY_TO_BOOT 4
#define UKE_STAGE_LOG_PROBED        5
#define UKE_STAGE_LOG_DONE          6
#define UKE_STAGE_BOOT_MEMORY       7
#define UKE_STAGE_HANDOFF_ARMED     8  /* UkeHandoffDxe opened the hand-off window */
#define UKE_STAGE_HANDOFF_PROGRESS  9  /* last progress seen, Detail = seconds left */
#define UKE_STAGE_HANDOFF_STALL     10 /* deadline passed: resetting */
#define UKE_STAGE_HANDOFF_DISARM    11 /* ExitBootServices reached, kernel owns the box */
#define UKE_STAGE_HANDOFF_OFF       12 /* the switch in the DSC is off */

//
// UkePersistBlock.Flags. They are the runtime image of the two DSC switches, written
// once per boot by UkeProgressDxe before anything can fault, and they are what the
// patched upstream exception handler reads: it links into DxeCore/CpuDxe, cannot see
// ukePkg's PCD token space, and must never touch DRAM on a board that is not this one.
//
#define UKE_PERSIST_FLAG_EXCEPTION  0x00000001U /* PcdUkePersistException: keep the dump */
#define UKE_PERSIST_FLAG_RESET      0x00000002U /* PcdUkeHandoffReset: reset after a crash */

typedef struct {
  UINT32    Stage;
  UINT32    Detail;
  UINT64    Tick;
} UKE_PERSIST_RECORD;

typedef struct {
  UINT32              Magic;
  UINT32              Version;
  UINT32              Boot;
  UINT32              Count;      /* records written this boot */
  UINT32              LastStage;
  UINT32              LastDetail;
  UINT32              Flags;      /* UKE_PERSIST_FLAG_*, this boot */
  UINT32              Crashes;    /* crashes recorded in this slot, ever */
  UKE_PERSIST_RECORD  Records[UKE_PERSIST_RECORDS];
} UKE_PERSIST_BLOCK;

//
// The crash slot. Keep in sync with the (duplicated) copy in
// UefiCpuPkg/Library/CpuExceptionHandlerLib/AArch64/CpuExceptionHandlerLib.c.
//
#define UKE_PERSIST_CRASH_OFFSET  0x400
#define UKE_PERSIST_CRASH_MAGIC   0x4B524355U /* "UCRK" */
#define UKE_PERSIST_CRASH_VERSION 1
#define UKE_PERSIST_TYPE_CHARS    16
#define UKE_PERSIST_NAME_CHARS    64

typedef struct {
  UINT32    Magic;        /* UKE_PERSIST_CRASH_MAGIC */
  UINT32    Version;      /* UKE_PERSIST_CRASH_VERSION */
  UINT32    Size;         /* sizeof (UKE_PERSIST_CRASH), a reader sanity check */
  UINT32    Boot;         /* UKE_PERSIST_BLOCK.Boot of the boot that faulted */
  UINT32    Vector;       /* EFI_EXCEPTION_TYPE: 0 sync, 1 IRQ, 2 FIQ, 3 SError */
  UINT32    EsrEc;        /* ESR_ELx bits[31:26] */
  UINT32    EsrIl;        /* ESR_ELx bit[25] */
  UINT32    NameChars;    /* valid bytes in Image[] */
  UINT64    Esr;          /* ESR_ELx raw */
  UINT64    Far;          /* FAR_ELx raw */
  UINT64    Elr;          /* faulting PC */
  UINT64    Spsr;
  UINT64    Sp;
  UINT64    Lr;
  UINT64    Fp;
  UINT64    X0;           /* first argument of the faulting frame, a hint */
  UINT64    ImageBase;    /* load base of the image that owns Elr, 0 if unknown */
  UINT64    ImageOffset;  /* Elr - ImageBase */
  CHAR8     Type[UKE_PERSIST_TYPE_CHARS];    /* "Synchronous", "IRQ", ... */
  CHAR8     Image[UKE_PERSIST_NAME_CHARS];   /* basename of the faulting image */
} UKE_PERSIST_CRASH;

STATIC inline UKE_PERSIST_BLOCK *
UkePersistBlock (
  VOID
  )
{
  return (UKE_PERSIST_BLOCK *)(UINTN)UKE_PERSIST_BASE;
}

STATIC inline UKE_PERSIST_CRASH *
UkePersistCrash (
  VOID
  )
{
  return (UKE_PERSIST_CRASH *)(UINTN)(UKE_PERSIST_BASE + UKE_PERSIST_CRASH_OFFSET);
}

/** TRUE when the crash slot holds a complete record (magic, version and the size the
 *  writer claims all agree). Never reads past the slot. */
STATIC inline BOOLEAN
UkePersistCrashValid (
  IN CONST UKE_PERSIST_CRASH  *Crash
  )
{
  return (BOOLEAN)((Crash->Magic == UKE_PERSIST_CRASH_MAGIC) &&
                   (Crash->Version == UKE_PERSIST_CRASH_VERSION) &&
                   (Crash->Size == sizeof (UKE_PERSIST_CRASH)));
}

/** Append a stage record. Safe to call from any firmware driver; never faults on a
 *  cold DRAM because the window is mapped by MemoryMapLib and not otherwise used. */
STATIC inline VOID
UkePersistStage (
  IN UINT32  Stage,
  IN UINT32  Detail
  )
{
  UKE_PERSIST_BLOCK  *Block;

  Block = UkePersistBlock ();
  if (Block->Magic != UKE_PERSIST_MAGIC) {
    Block->Magic   = UKE_PERSIST_MAGIC;
    Block->Version = UKE_PERSIST_VERSION;
    Block->Boot    = 0;
    Block->Count   = 0;
  }

  Block->Records[Block->Count % UKE_PERSIST_RECORDS].Stage  = Stage;
  Block->Records[Block->Count % UKE_PERSIST_RECORDS].Detail = Detail;
  /* No counter here: AsmReadCntpct lives in ArmLib, and this header is included by
   * drivers that do not link it. The tick is diagnostic only, so a zero is enough. */
  Block->Records[Block->Count % UKE_PERSIST_RECORDS].Tick   = 0;
  Block->Count     += 1;
  Block->LastStage  = Stage;
  Block->LastDetail = Detail;

  /* Normal memory, read back by a later boot; a compiler barrier keeps the stores. */
  __asm__ volatile ("" ::: "memory");
}

#endif /* UKE_PERSIST_H_ */
