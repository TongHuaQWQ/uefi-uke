/** @file
  Hand-off watchdog: bring the tablet back to the menu without a long press.

  What happened on hardware: booting the payload's kernel entry shows the DarwinBoot
  bars and then, on the text console above them, XNU's own line

      Unhandled implementation specific error

  (osfmk/arm64/sleh.c, arm64_implementation_specific_error () -> panic_plain ()), and
  the tablet then does nothing at all. Control has left the DXE drivers by then, so no
  firmware code runs, the power key does nothing, and the only way out is a long press
  - which loses the pram buffers this firmware's diagnostics live in.

  This driver makes a *stalled* loader self-recover: while firmware still owns the
  machine it keeps a deadline running, and when the payload stops making observable
  progress it resets the platform, so the next boot lands in the UniXNU menu again.

  How the deadline works on this board
  ------------------------------------
  Timer events are dead here: UkeProgressDxe arms a 100 ms periodic event, busy-waits
  two seconds and gets zero callbacks (its "UKE-BEAT timer probe: 0 callbacks" line),
  so a watchdog that only wakes on a timer would never wake at all. The deadline is
  therefore read from the architected counter (CNTPCT_EL0 - a `mrs`, no interrupt, no
  library) and evaluated at every checkpoint firmware still reaches:

    * gBS->Stall            every vendor/loader poll loop and every hardware timeout
    * gBS->StartImage       the payload image is being started: where the window opens
    * gBS->WaitForEvent     a key arrived, i.e. a human is driving the menu
    * gBS->ExitBootServices the hand-off reached the kernel: the window closes for good
    * the periodic event    only when the entry probe proved timers are delivered

  Checkpoints are not progress. Only these refresh the deadline:

    * a new pram stage record (UkePersistStage: a firmware driver moved on)
    * gBS->StartImage entering and returning
    * gBS->WaitForEvent returning, and the periodic tick on a board where the probe saw
      a callback - both mean "not a busy wait", so an idle menu can never be mistaken
      for a stall and reset while it waits for a key

  Two safety rules keep a human out of the blast radius. A checkpoint that follows a
  quiet gap (no checkpoint for UKE_HANDOFF_QUIET_MS) re-baselines the deadline instead
  of judging it - a person thinking about the menu produces sparse checkpoints, a stuck
  poll loop produces dense ones. And the window does not exist at all before the
  payload image is started, so nothing that runs during DXE dispatch can trip it.

  What this does not cover, stated plainly: a payload that spins with no boot-service
  calls at all produces no checkpoint, and neither does anything after ExitBootServices
  (the XNU panic above is post-hand-off). Those need a hardware watchdog - see the
  write-up, section "residual risk".

  Every failure here is logged and non-fatal: a Status is printed, the boot continues.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/DebugLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/PcdLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiRuntimeServicesTableLib.h>

#include <Guid/EventGroup.h>

#include "UkePersist.h"
#include "UkePramLog.h"

//
// The reset path. ResetSystemRuntimeDxe is in this image (FV FFS
// 4B28E4C7-FF36-4e10-93CF-A82159E777C5) and its ResetSystemLib is
// ArmPkg/Library/ArmPsciResetSystemLib (SiliciumPkg.dsc.inc:211-212), i.e. PSCI
// SYSTEM_RESET through ArmMonitorLib: the same call the platform's own boot manager
// already makes for gRT->ResetSystem (EfiResetShutdown) at BootManager.c:221, and the
// same one a long press produces. Going through gRT->ResetSystem (EfiResetCold) rather
// than a raw SMC keeps the platform's reset semantics and adds no hypervisor call this
// tree has not already proven on this board.
//
#define UKE_HANDOFF_RESET_TYPE  EfiResetCold

//
// A gap between checkpoints at least this long means "no one is spinning": the next
// checkpoint re-baselines the deadline instead of judging it. It only has to be longer
// than the iteration time of a polling loop and shorter than a human's pause.
//
#define UKE_HANDOFF_QUIET_MS  3000U

typedef EFI_STATUS (EFIAPI *UKE_START_IMAGE)(
  IN     EFI_HANDLE  ImageHandle,
  OUT    UINTN       *ExitDataSize,
  OUT    CHAR16      **ExitData OPTIONAL
  );

typedef EFI_STATUS (EFIAPI *UKE_STALL)(IN UINTN Microseconds);

typedef EFI_STATUS (EFIAPI *UKE_WAIT_FOR_EVENT)(
  IN  UINTN        NumberOfEvents,
  IN  EFI_EVENT    *Event,
  OUT UINTN        *Index
  );

typedef EFI_STATUS (EFIAPI *UKE_EXIT_BOOT_SERVICES)(
  IN EFI_HANDLE  ImageHandle,
  IN UINTN       MapKey
  );

STATIC UKE_START_IMAGE        mOriginalStartImage;
STATIC UKE_STALL              mOriginalStall;
STATIC UKE_WAIT_FOR_EVENT     mOriginalWaitForEvent;
STATIC UKE_EXIT_BOOT_SERVICES mOriginalExitBootServices;

STATIC UINT64   mFreq;              /* CNTFRQ_EL0 */
STATIC UINT64   mTimeoutTicks;      /* PcdUkeHandoffTimeoutSeconds in ticks */
STATIC UINT64   mQuietTicks;        /* UKE_HANDOFF_QUIET_MS in ticks */
STATIC UINT64   mLastProgress;      /* CNTPCT at the last progress event */
STATIC UINT64   mLastCheckpoint;    /* CNTPCT at the previous checkpoint */
STATIC UINT64   mWindowStart;       /* CNTPCT when the window opened */
STATIC UINT32   mBoot;              /* UkePersistBlock ()->Boot at entry */
STATIC UINT32   mSeenStages;        /* stage record count at the last checkpoint */
STATIC UINT32   mCheckpoints;       /* checkpoints taken inside the window */
STATIC BOOLEAN  mArmed;             /* a payload image has been started */
STATIC BOOLEAN  mDisarmed;          /* hand-off reached the kernel, or no window */
STATIC BOOLEAN  mTimersAlive;       /* the probe saw at least one callback */
STATIC BOOLEAN  mInHook;            /* re-entrancy guard for the wrappers */

/**
  CNTPCT_EL0: the architected physical counter. Reading it needs no interrupt, no
  library and no allocation, which is why the deadline is measured with it.

  @retval the counter value in ticks
**/
STATIC
UINT64
UkeHandoffNow (
  VOID
  )
{
  UINT64  Value;

  __asm__ volatile ("isb; mrs %0, cntpct_el0" : "=r" (Value));
  return Value;
}

/**
  Seconds since the window opened, for the log lines only.

  @param[in]  Now  CNTPCT at the caller

  @retval whole seconds
**/
STATIC
UINT64
UkeHandoffElapsed (
  IN UINT64  Now
  )
{
  if (mFreq == 0) {
    return 0;
  }

  return (Now - mWindowStart) / mFreq;
}

/**
  Log the decision with a timestamp, stage it in pram, and reset the platform.

  The pram record is what the next boot prints (UkeProgressDxe's UKE-PREV lines and
  UkeBootMemoryDxe's menu line), so a reset the watchdog decided on is not a mystery on
  the boot after it.

  @param[in]  Now        CNTPCT at the checkpoint that gave up
  @param[in]  Reason     short ASCII tag for the log line
  @param[in]  Checkpoint how many checkpoints the window had seen
**/
STATIC
VOID
UkeHandoffReset (
  IN UINT64  Now,
  IN CHAR8   *Reason,
  IN UINT32  Checkpoint
  )
{
  EFI_STATUS  Status;
  EFI_TIME    Time;
  UINT32      Limit;

  Limit = (UINT32)((mFreq != 0) ? (mTimeoutTicks / mFreq) : 0);

  Status = gRT->GetTime (&Time, NULL);
  if (!EFI_ERROR (Status) && (Time.Year >= 2000)) {
    DEBUG ((
      DEBUG_ERROR,
      "UKE-WDOG: %a, no progress for %lu s of %u s (%u checkpoints) at %04u-%02u-%02u %02u:%02u:%02u, resetting\n",
      Reason,
      UkeHandoffElapsed (Now),
      Limit,
      Checkpoint,
      Time.Year, Time.Month, Time.Day,
      Time.Hour, Time.Minute, Time.Second
      ));
  } else {
    /* No usable RTC on this board: uptime is the timestamp, and the Status is kept so a
     * failed GetTime is not silently reported as a wall clock of zeroes. */
    DEBUG ((
      DEBUG_ERROR,
      "UKE-WDOG: %a, no progress for %lu s of %u s (%u checkpoints), no RTC (%r), resetting\n",
      Reason,
      UkeHandoffElapsed (Now),
      Limit,
      Checkpoint,
      Status
      ));
  }

  UkePersistStage (UKE_STAGE_HANDOFF_STALL, (UINT32)UkeHandoffElapsed (Now));

  if (gRT->ResetSystem != NULL) {
    gRT->ResetSystem (UKE_HANDOFF_RESET_TYPE, EFI_SUCCESS, 0, NULL);
  }

  /* Reaching here means the reset did not happen (no runtime reset driver, or it
   * returned). Never fatal: say so and let the boot continue exactly as it would have. */
  mDisarmed = TRUE;
  DEBUG ((DEBUG_ERROR, "UKE-WDOG: reset did not happen, deadline abandoned\n"));
  UkePersistStage (UKE_STAGE_HANDOFF_DISARM, 0);
}

/**
  Evaluate the deadline. Called from every checkpoint while the window is open.

  @param[in]  Now      CNTPCT at the checkpoint
  @param[in]  Progress TRUE when the caller also counts as progress
  @param[in]  Reason   short ASCII tag for the log line
**/
STATIC
VOID
UkeHandoffCheck (
  IN UINT64   Now,
  IN BOOLEAN  Progress,
  IN CHAR8    *Reason
  )
{
  UKE_PERSIST_BLOCK  *Block;
  UINT64             Gap;

  if (mDisarmed || !mArmed) {
    return;
  }

  mCheckpoints += 1;
  Gap           = Now - mLastCheckpoint;
  mLastCheckpoint = Now;

  //
  // A new stage record means a firmware driver moved on. The stage log is the one
  // progress channel that does not need the payload's cooperation.
  //
  Block = UkePersistBlock ();
  if ((Block->Magic == UKE_PERSIST_MAGIC) && (Block->Count != mSeenStages)) {
    mSeenStages = Block->Count;
    mLastProgress = Now;
    return;
  }

  if (Progress) {
    mLastProgress = Now;
    return;
  }

  //
  // A checkpoint after a quiet gap is a human, not a spinning loop: re-baseline instead
  // of judging the deadline. This is what keeps an idle menu safe even though the menu's
  // own countdown never advances without a working timer.
  //
  if (Gap >= mQuietTicks) {
    mLastProgress = Now;
    return;
  }

  if ((Now - mLastProgress) < mTimeoutTicks) {
    return;
  }

  UkeHandoffReset (Now, Reason, mCheckpoints);
}

/**
  Periodic tick. A checkpoint; and, only when the entry probe saw a callback, also
  progress - on a board with working timers the menu counts down and redraws with
  nobody touching it.
**/
STATIC
VOID
EFIAPI
UkeHandoffTick (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  mTimersAlive = TRUE;

  //
  // A tick can arrive in the middle of a hook's own bookkeeping (an interrupt during the
  // pram write). Skip that one rather than re-entering the decision path: the next tick
  // is a second away.
  //
  if (!mInHook) {
    mInHook = 1;
    UkeHandoffCheck (UkeHandoffNow (), TRUE, "tick");
    mInHook = 0;
  }
}

/**
  Wrapper for gBS->StartImage: starting the payload image opens the window, and both
  the entry and the return count as progress.
**/
STATIC
EFI_STATUS
EFIAPI
UkeHandoffStartImage (
  IN     EFI_HANDLE  ImageHandle,
  OUT    UINTN       *ExitDataSize,
  OUT    CHAR16      **ExitData OPTIONAL
  )
{
  EFI_STATUS  Status;
  UINT64      Now;

  if (mInHook) {
    return mOriginalStartImage (ImageHandle, ExitDataSize, ExitData);
  }

  mInHook = 1;
  Now     = UkeHandoffNow ();

  if (!mDisarmed && !mArmed) {
    mArmed          = TRUE;
    mWindowStart    = Now;
    mLastProgress   = Now;
    mLastCheckpoint = Now;
    mSeenStages     = UkePersistBlock ()->Count;
    UkePersistStage (UKE_STAGE_HANDOFF_ARMED, (UINT32)(mTimeoutTicks / mFreq));
    DEBUG ((
      DEBUG_WARN,
      "UKE-WDOG: window open, no progress for %u s resets\n",
      (UINT32)(mTimeoutTicks / mFreq)
      ));
  } else {
    UkeHandoffCheck (Now, TRUE, "start");
  }

  //
  // The guard has to be released before the original runs: the payload runs *inside* this
  // call, and every checkpoint it produces would otherwise look like a nested call and be
  // skipped - which is the one case this driver exists to see.
  //
  mInHook = 0;

  Status  = mOriginalStartImage (ImageHandle, ExitDataSize, ExitData);

  mInHook = 1;
  UkeHandoffCheck (UkeHandoffNow (), TRUE, "start-return");
  mInHook = 0;
  return Status;
}

/**
  Wrapper for gBS->WaitForEvent: a returned wait is progress. The menu blocks here
  between key presses, so this is also the event that tells a human is present.
**/
STATIC
EFI_STATUS
EFIAPI
UkeHandoffWaitForEvent (
  IN  UINTN      NumberOfEvents,
  IN  EFI_EVENT  *Event,
  OUT UINTN      *Index
  )
{
  EFI_STATUS  Status;

  Status = mOriginalWaitForEvent (NumberOfEvents, Event, Index);
  if (!mInHook) {
    mInHook = 1;
    if (!EFI_ERROR (Status)) {
      UkeHandoffCheck (UkeHandoffNow (), TRUE, "event");
    }

    mInHook = 0;
  }

  return Status;
}

/**
  Restamp the kernel slot as "-YES": firmware code has run that only runs when the payload is actually
  being started, so the next boot can tell a kernel that died early from a kernel that never ran.

  Read-modify-write of the slot UkeBootMemoryDxe stamped "-NO" earlier in this boot, keeping its
  counter so the two readings cannot be confused across boots. Non-fatal by construction: no result of
  this function is acted on here, and a board that never reaches ExitBootServices simply keeps "-NO".
**/
STATIC
VOID
UkeHandoffStampKernel (
  VOID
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
  // The slot is Reserved in MemoryMapLib, so it is written directly and only checked for being
  // described: an unmapped store would fault here, after everything else has already worked.
  //
  Status = gDS->GetMemorySpaceDescriptor (UKE_PRAM_STAMP_KERNEL & ~(UINT64)(EFI_PAGE_SIZE - 1), &Descriptor);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UKEMARK: kernel 0x%lx not described %r, hand-off not stamped\n", UKE_PRAM_STAMP_KERNEL, Status));
    return;
  }

  Slot  = (UINT8 *)(UINTN)UKE_PRAM_STAMP_KERNEL;
  Count = UkeStampCount (Slot, UKE_PRAM_STAMP_KERNEL_TAG, Previous);
  if (Count == 0) {
    DEBUG ((DEBUG_ERROR, "UKEMARK: kernel 0x%lx holds \"%a\", no counter to keep\n", UKE_PRAM_STAMP_KERNEL, Previous));
  }

  UkeStampWrite (Slot, UKE_PRAM_STAMP_KERNEL_TAG, Count, "-YES");
  for (Index = 0; Index < UKE_PRAM_STAMP_BYTES; Index++) {
    Written[Index] = (CHAR8)(((Slot[Index] >= 0x20) && (Slot[Index] < 0x7f)) ? Slot[Index] : '.');
  }

  Written[UKE_PRAM_STAMP_BYTES] = '\0';
  DEBUG ((DEBUG_WARN, "UKEMARK: kernel 0x%lx reached the hand-off, wrote \"%a\"\n", UKE_PRAM_STAMP_KERNEL, Written));
}

/**
  Wrapper for gBS->ExitBootServices: the hand-off reached the kernel, which owns the
  machine from here. The window closes for good - this is the "do not cut a deliberate
  long kernel boot short" half of the deal, and it is what makes a default-on switch
  safe to ship.
**/
STATIC
EFI_STATUS
EFIAPI
UkeHandoffExitBootServices (
  IN EFI_HANDLE  ImageHandle,
  IN UINTN       MapKey
  )
{
  if (!mDisarmed) {
    mDisarmed = TRUE;
    DEBUG ((
      DEBUG_WARN,
      "UKE-WDOG: ExitBootServices after %lu s, hand-off reached the kernel, watchdog off\n",
      UkeHandoffElapsed (UkeHandoffNow ())
      ));
    UkePersistStage (UKE_STAGE_HANDOFF_DISARM, 1);
  }

  return mOriginalExitBootServices (ImageHandle, MapKey);
}

/**
  ExitBootServices notification: the same "hand-off reached the kernel" decision as the
  wrapper above, for a caller that cached gBS->ExitBootServices before it was hooked.

  @param[in]  Event    the ExitBootServices event
  @param[in]  Context  unused
**/
STATIC
VOID
EFIAPI
UkeHandoffExitBootServicesNotify (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UkeHandoffStampKernel ();
  if (!mDisarmed) {
    mDisarmed = TRUE;
    DEBUG ((DEBUG_WARN, "UKE-WDOG: ExitBootServices notify, watchdog off\n"));
    UkePersistStage (UKE_STAGE_HANDOFF_DISARM, 2);
  }
}

/**
  Wrapper for gBS->Stall: the checkpoint that survives a dead timer path. A poll loop
  that keeps timing out reaches it over and over and never makes progress, which is the
  shape of a stuck loader.
**/
STATIC
EFI_STATUS
EFIAPI
UkeHandoffStall (
  IN UINTN  Microseconds
  )
{
  if (!mInHook) {
    mInHook = 1;
    UkeHandoffCheck (UkeHandoffNow (), FALSE, "stall");
    mInHook = 0;
  }

  return mOriginalStall (Microseconds);
}

EFI_STATUS
EFIAPI
UkeHandoffDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   Event;
  UINT32      Seconds;
  BOOLEAN     ProbeSawTick;

  if (!PcdGetBool (PcdUkeHandoffReset)) {
    UkePersistStage (UKE_STAGE_HANDOFF_OFF, 0);
    DEBUG ((
      DEBUG_WARN,
      "UKE-WDOG: off (PcdUkeHandoffReset=FALSE), a stalled hand-off will not reset the board\n"
      ));
    //
    // Still register the ExitBootServices notification, even though no deadline is being kept: it is
    // the last firmware code that runs before the kernel's first instruction, and it is where the
    // kernel launch stamp is rewritten. Nothing else in this driver is armed in this mode.
    //
    Status = gBS->CreateEventEx (
                    EVT_NOTIFY_SIGNAL,
                    TPL_CALLBACK,
                    UkeHandoffExitBootServicesNotify,
                    NULL,
                    &gEfiEventExitBootServicesGuid,
                    &Event
                    );
    DEBUG ((
      DEBUG_WARN,
      "UKE-WDOG: kernel-launch stamp %a\n",
      EFI_ERROR (Status) ? "cannot be armed (no ExitBootServices notify)" : "armed (notify only)"
      ));
    return EFI_SUCCESS;
  }

  Seconds = PcdGet32 (PcdUkeHandoffTimeoutSeconds);
  if ((Seconds == 0) || (Seconds > 3600)) {
    DEBUG ((DEBUG_WARN, "UKE-WDOG: PcdUkeHandoffTimeoutSeconds %u out of range, using 20\n", Seconds));
    Seconds = 20;
  }

  __asm__ volatile ("mrs %0, cntfrq_el0" : "=r" (mFreq));
  if (mFreq == 0) {
    DEBUG ((DEBUG_ERROR, "UKE-WDOG: CNTFRQ_EL0 reads 0, no deadline possible, watchdog off\n"));
    return EFI_SUCCESS;
  }

  mTimeoutTicks = mFreq * Seconds;
  //
  // The quiet gap has to stay below the timeout, or every checkpoint would re-baseline
  // and the deadline could never pass; and it has to stay above a polling loop's
  // iteration time, or a busy wait would look like a human pause.
  //
  mQuietTicks = mFreq * (UKE_HANDOFF_QUIET_MS / 1000U);
  if (mQuietTicks >= mTimeoutTicks) {
    mQuietTicks = mTimeoutTicks / 2;
  }
  mArmed          = FALSE;
  mDisarmed       = FALSE;
  mInHook         = FALSE;
  mCheckpoints    = 0;
  mTimersAlive    = FALSE;
  mBoot           = UkePersistBlock ()->Boot;
  mSeenStages     = UkePersistBlock ()->Count;
  mLastCheckpoint = UkeHandoffNow ();

  //
  // Probe the timer path the way UkeProgressDxe does, and believe it only if a callback
  // actually arrives. "Timer armed" is not "timers work", and on this board that is the
  // difference between a watchdog and a boot that never ends.
  //
  Event = NULL;
  ProbeSawTick = FALSE;
  Status = gBS->CreateEvent (EVT_TIMER, TPL_CALLBACK, UkeHandoffTick, NULL, &Event);
  if (!EFI_ERROR (Status)) {
    Status = gBS->SetTimer (Event, TimerPeriodic, 500U * 1000U * 10U);
    if (!EFI_ERROR (Status)) {
      gBS->Stall (1200U * 1000U);       /* goes through the original Stall: not hooked yet */
      ProbeSawTick = mTimersAlive;
      if (!ProbeSawTick) {
        gBS->CloseEvent (Event);
        Event = NULL;
      }
    } else {
      DEBUG ((DEBUG_ERROR, "UKE-WDOG: cannot arm the 1 s tick: %r, hooks only\n", Status));
      gBS->CloseEvent (Event);
      Event = NULL;
    }
  } else {
    DEBUG ((DEBUG_ERROR, "UKE-WDOG: cannot create the tick event: %r, hooks only\n", Status));
  }

  mTimersAlive = ProbeSawTick;

  mOriginalStartImage       = gBS->StartImage;
  gBS->StartImage           = UkeHandoffStartImage;
  mOriginalStall            = gBS->Stall;
  gBS->Stall                = UkeHandoffStall;
  mOriginalWaitForEvent     = gBS->WaitForEvent;
  gBS->WaitForEvent         = UkeHandoffWaitForEvent;
  mOriginalExitBootServices = gBS->ExitBootServices;
  gBS->ExitBootServices     = UkeHandoffExitBootServices;

  //
  // A notification as well as the wrapper: ExitBootServices is also reachable through a
  // pointer cached before the hook, and this is the last firmware code that runs before
  // the kernel.
  //
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  UkeHandoffExitBootServicesNotify,
                  NULL,
                  &gEfiEventExitBootServicesGuid,
                  &Event
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UKE-WDOG: cannot arm the ExitBootServices notify: %r\n", Status));
  }

  DEBUG ((
    DEBUG_WARN,
    "UKE-WDOG: armed, timeout %u s, quiet %u ms, timer path %a, boot %u, reset %a\n",
    Seconds,
    UKE_HANDOFF_QUIET_MS,
    (mTimersAlive ? "alive" : "dead (decisions at StartImage/Stall/WaitForEvent)"),
    mBoot,
    "EfiResetCold"
    ));
  UkePersistStage (UKE_STAGE_HANDOFF_PROGRESS, Seconds);

  return EFI_SUCCESS;
}
