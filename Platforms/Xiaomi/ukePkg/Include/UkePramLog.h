/** @file
  The kernel's own log, left in the reserved pram window for the next boot to print.

  The panel is this board's only console and the only way to read it is a photograph. The pram window
  that already carries XNU's panic record (see UkeBootMemoryDxe's ReadPanicAt) is real DRAM that no OS
  allocates and that survives a reset, so the kernel writes a snapshot of its message buffer there on a
  timer, and the firmware that boots next lifts it into its own log - the one the host collects as
  log/<model>-<date>.log. No photograph, no QR, no storage driver inside the kernel.

  One owner for the geometry. The window base/size are `[payload.adt] panic_region` in the device
  repository's board.toml, emitted by the core generator as the root `pram` node XNU maps and as
  /chosen/embedded-panic-log-size. A second copy of these two numbers is how this port has lost four
  rounds already, so both drivers that read the window include this header, and the record constants
  below are mirrored in exactly one kernel file (package/UkeLastLog.c). work/analysis/check-log-pram.py
  parses both sources and fails when they disagree.

  Layout of the window (physical addresses; the kernel has it mapped write-combining):

    0x9FFE00000  + 0x000000  XNU's struct embedded_panic_header (sizeof 0xE1, packed,
                             osfmk/kern/debug.h) followed by the panic text, which grows forward
                             without wrapping and is capped by gPanicSize - 0xE1
    0x9FFE00000  + 0x1C0000  UKE_LOG_ARENA_OFFSET: this record. Two 128 KiB slots, each a 32-byte
                             header followed by the newest bytes of msgbuf
    0x9FFE00000  + 0x200000  end of the window = end of physical DRAM (dts/uke.dts: the memory node
                             stops at 0x9FFE00000 for exactly this reservation)

  Why 0x1C0000 and not "the free half": the panic text starts at +0xE1 and is bounded by
  gPanicSize - 0xE1 = 0x1BFF1F bytes, so a panic whose text exceeded 1,835,807 bytes would reach the
  arena. Nothing observed comes close (the panic records seen on this board are a few KiB), the kernel
  writer stands down as soon as the header says FUNK, and a real panic outrankning the log snapshot is
  the correct priority anyway.

  Why two slots: the writer re-copies msgbuf through write-combining memory while the machine may be
  reset at any instant. Slot = Sequence & 1, and Commit is cleared before the text is written and set
  only after, so a reset mid-copy damages one slot and the reader still finds the previous snapshot in
  the other. No CRC is needed for that: a torn slot is detected by its own Commit word.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef UKE_PRAM_LOG_H_
#define UKE_PRAM_LOG_H_

#include <Uefi.h>
#include <Library/BaseLib.h>
/* ZeroMem and CopyMem, used by the boot stamps below (UkeStampWrite). */
#include <Library/BaseMemoryLib.h>

/* [payload.adt] panic_region in the device repository's board.toml (0x9FFE00000:0x200000). The last
 * 2 MiB of the managed 5 GiB run: real DRAM, never handed to XNU's VM (owned_memory_size stops a
 * gibibyte below), and outside DarwinBoot's window. */
#define UKE_PRAM_WINDOW_BASE  0x9FFE00000ULL
#define UKE_PRAM_WINDOW_SIZE  0x200000ULL

#define UKE_LOG_ARENA_OFFSET  0x1C0000ULL  /* 256 KiB tail of the window */
#define UKE_LOG_SLOT_BYTES    0x20000ULL   /* 128 KiB per slot, two slots end exactly at 0x200000 */
#define UKE_LOG_SLOTS         2

#define UKE_LOG_MAGIC     0x474F4C55U /* 'ULOG' little-endian, i.e. the bytes 55 4C 4F 47 */
#define UKE_LOG_COMMIT    0x54494D43U /* 'CMIT': the text below this header is complete */
#define UKE_LOG_VERSION   1U
#define UKE_LOG_FLAG_PANIC_ENTRY  0x1U /* snapshot taken on the way into panic() */

/**
  The record header. The kernel writes exactly these fields in this order
  (package/UkeLastLog.c, uke_log_record_write()); 32 bytes, no padding.
**/
typedef struct {
  UINT32    Magic;      /* UKE_LOG_MAGIC */
  UINT32    Version;    /* UKE_LOG_VERSION */
  UINT32    Sequence;   /* snapshot counter, 1-based, monotonic; slot = Sequence & 1 */
  UINT32    Length;     /* text bytes that follow this header */
  UINT32    Capacity;   /* text capacity of this slot */
  UINT32    Commit;     /* UKE_LOG_COMMIT only once the text is fully written */
  UINT32    Flags;      /* UKE_LOG_FLAG_* */
  UINT32    Reserved;   /* 0 */
} UKE_LOG_RECORD_HEADER;

STATIC_ASSERT (sizeof (UKE_LOG_RECORD_HEADER) == 32, "log record header must stay 32 bytes");
STATIC_ASSERT (OFFSET_OF (UKE_LOG_RECORD_HEADER, Sequence) == 0x08, "log record offset moved");
STATIC_ASSERT (OFFSET_OF (UKE_LOG_RECORD_HEADER, Length) == 0x0C, "log record offset moved");
STATIC_ASSERT (OFFSET_OF (UKE_LOG_RECORD_HEADER, Capacity) == 0x10, "log record offset moved");
STATIC_ASSERT (OFFSET_OF (UKE_LOG_RECORD_HEADER, Commit) == 0x14, "log record offset moved");

#define UKE_LOG_TEXT_CAPACITY  ((UINT32)(UKE_LOG_SLOT_BYTES - sizeof (UKE_LOG_RECORD_HEADER)))

/* Arena + slots must stay inside the window, and the last slot must end exactly at its end. */
STATIC_ASSERT (
  (UKE_LOG_ARENA_OFFSET + UKE_LOG_SLOTS * UKE_LOG_SLOT_BYTES) == UKE_PRAM_WINDOW_SIZE,
  "log arena does not end at the end of the pram window"
  );

/*
  Boot stamps: three 32-byte strings that turn "the window came back empty" into an answerable
  question. Every reader this port has built reports the same three zero words and then admits, in
  its own log line, that it cannot tell "DRAM did not survive" from "the kernel never wrote". It also
  cannot tell either of them from a third, much more specific state: XNU's check_for_panic_log() does
  bzero (gPanicBase, gPanicSize) on entry, so reaching PE_create_console() erases the window before
  the interrupt-controller code that stages beacons into it ever runs.

  BELOW and INSIDE are written once per boot by UkeBootMemoryDxe and read by the next boot:

    BELOW   one page below the window, outside what XNU's bzero covers: "did DRAM survive the reset
            at all". Without it an empty window is ambiguous.
    INSIDE  in the window, past the 64 KiB a "panic(" scan reads and clear of +0x1100 and the log
            arena: "and did anything zero the window", i.e. did the kernel reach PE_create_console().
    KERNEL  written a second time at ExitBootServices (UkeHandoffDxe), the last firmware code that
            runs before the kernel starts. Its suffix separates "the payload was never started from
            the menu" from "it was started and died before the kernel touched the window" - otherwise
            that needs a photograph of the panel.

  All three sit in the gibibyte above 0x9C0000000 that the kernel's VM does not own (owned_memory_size
  is 4 GiB from 0x8C0000000; the window is the tail of the 5 GiB node that follows), so the only
  writes they can see are ours and XNU's bzero.
*/
#define UKE_PRAM_STAMP_BYTES       32
#define UKE_PRAM_STAMP_BELOW       0x9FFDFF000ULL   /* one page below the window */
#define UKE_PRAM_STAMP_INSIDE      0x9FFE30000ULL   /* inside the window, past the "panic(" scan */
#define UKE_PRAM_STAMP_KERNEL      0x9FFDFD000ULL   /* below again: did the hand-off reach the kernel */
#define UKE_PRAM_STAMP_BELOW_TAG   "UKEMARK0-"
#define UKE_PRAM_STAMP_INSIDE_TAG  "UKEMARK1-"
#define UKE_PRAM_STAMP_KERNEL_TAG  "UKEMARK2-"

/** The boot counter a stamp carries, or 0 when the slot holds anything else. Text gets its rendering. */
STATIC inline UINT32
UkeStampCount (
  IN  CONST UINT8  *Slot,
  IN  CONST CHAR8  *Tag,
  OUT CHAR8        *Text
  )
{
  UINTN   Index;
  UINTN   TagLength;
  UINT32  Count;

  for (Index = 0; Index < UKE_PRAM_STAMP_BYTES; Index++) {
    Text[Index] = (CHAR8)(((Slot[Index] >= 0x20) && (Slot[Index] < 0x7f)) ? Slot[Index] : '.');
  }

  Text[UKE_PRAM_STAMP_BYTES] = '\0';
  TagLength                  = AsciiStrLen (Tag);
  Count                      = 0;
  if (AsciiStrnCmp (Text, Tag, TagLength) == 0) {
    for (Index = TagLength; (Index < UKE_PRAM_STAMP_BYTES) && (Text[Index] >= '0') && (Text[Index] <= '9'); Index++) {
      Count = Count * 10 + (UINT32)(Text[Index] - '0');
    }
  }

  return Count;
}

/** Write tag + count + suffix into the slot, cleared first so no digit of an older value survives. */
STATIC inline VOID
UkeStampWrite (
  IN UINT8        *Slot,
  IN CONST CHAR8  *Tag,
  IN UINT32       Count,
  IN CONST CHAR8  *Suffix
  )
{
  CHAR8   Decimal[12];
  UINTN   Digits;
  UINTN   At;
  UINTN   Index;
  UINT32  Value;

  Value  = Count;
  Digits = 0;
  do {
    Decimal[Digits++] = (CHAR8)('0' + (Value % 10));
    Value            /= 10;
  } while (Value != 0);

  ZeroMem (Slot, UKE_PRAM_STAMP_BYTES);
  At = AsciiStrLen (Tag);
  CopyMem (Slot, (VOID *)Tag, At);
  for (Index = 0; Index < Digits; Index++) {
    Slot[At + Index] = (UINT8)Decimal[Digits - 1 - Index];
  }

  At += Digits;
  for (Index = 0; (Suffix[Index] != '\0') && ((At + Index) < UKE_PRAM_STAMP_BYTES); Index++) {
    Slot[At + Index] = (UINT8)Suffix[Index];
  }
}

#endif /* UKE_PRAM_LOG_H_ */
