/** @file
  UkeButtonsDxe - a console input device for the Xiaomi Pad 7 (uke, SM7675).

  Why this driver exists
  ----------------------
  Nothing on this tablet can be selected today: the UniXNU menu waits on
  gST->ConIn->WaitForKey (UniXNULib/Menu.c:167) and decodes the strokes it reads
  (Menu.c:219-232), and the QR log viewer does the same thing
  (AdvancedLogDxe.c:544, :564).  gST->ConIn always exists, because ConSplitter
  installs its virtual protocol unconditionally (ConSplitter.c:497-498), but it is
  an empty aggregator unless some handle carries EFI_SIMPLE_TEXT_INPUT_PROTOCOL
  *and* a device path that is already in the ConIn variable
  (ConPlatform.c:263-270).  There is no xHCI host controller on this board, so
  there is no USB keyboard either.

  The stock ButtonsDxe is such a producer on other Qualcomm boards, but on this one
  its key tables have to come from /soc/buttons/{platform-key-maps,gpio-configs,
  key-maps}, and neither the DT this firmware is handed (Resources/DTBs/uke.dtb,
  decompiled: no /soc/buttons node) nor the only DTBO overlay on the tablet
  (dtbo_a.img entry 0, decompiled: PMIC/PON and gpio-keys material only) has those
  nodes.  What it would publish is therefore unavailable.

  This driver owns the keypad vendor device path the platform *already* puts into
  the ConIn variable - KeypadDevicePath in BootDevices.h:39-59, GUID
  gQcomKeypadDeviceGuid (QcomPkg.dec:44) - so ConPlatform marks the handle, BDS
  connects it, and ConSplitter forwards whatever this driver reports to gST->ConIn.
  Nothing else in the boot flow has to change.

  What the keys are, as far as the tablet's own device trees say
  -------------------------------------------------------------
  From dtbo_a.img entry 0 (the only overlay, 591 817 B, decompiled to
  fragment@1/__overlay__/qcom,pmk8550@0 and fragment@17/__overlay__/gpio_key):

    * power       -> pon_hlos@1300/pmk8550_pwrkey, linux,code 0x74 (KEY_POWER);
                     interrupts = <0x00 0x13 0x07 0x03>
    * volume down -> same PON node, "resin", linux,code 0x72 (KEY_VOLUMEDOWN);
                     interrupts = <0x00 0x13 0x06 0x03>
    * volume up   -> gpio_key/vol_up, gpios = <&pmxr2230_gpios 0x06 0x01>
                     (PMIC GPIO 6 on the secondary PMXR2230, active low);
                     pinctrl /fragment@2/__overlay__/qcom,pmxr2230@1/pinctrl@8800
                     /key_vol_up/key_vol_up_default

  None of the three is a TLMM pin: the volume keys are *not* on the SoC pinctrl
  block, which is why a TLMM GPIO read (the third option in the brief) cannot see
  them even in principle.

  Key source: what this tree documents, and what it does not
  ---------------------------------------------------------
  The brief asked for PmicDxe first, then SPMIDxe, then TLMM.  What is actually
  reachable from headers in this tree is only the first half of one of those:

    * PmicDxe (PmicDxeLa.efi) does publish gQcomPmicPonProtocolGuid - the GUID is
      declared in QcomPkg.dec:78 and the interface in Protocol/EFIPmicPon.h, and a
      byte scan of PmicDxeLa.efi finds both it and gQcomPmicVersionProtocolGuid
      (see the accompanying analysis).  But that interface has exactly four
      members - GetSpareReg, SetSpareReg, GetPonReason, WarmResetStatus
      (EFIPmicPon.h:177-183) - and none of them is a key-press status read:
      GetPonReason reports a *latched* power-on reason
      (EFIPmicPon.h:76-84, :146-148), so it says "why did this boot happen",
      not "is a key down now".  There is no PON RT-status, GPIO or IRQ accessor in
      the header, so the "read the PMK8550 PON key-press status registers" plan is
      not expressible through it, and the register offsets it would need appear
      nowhere in this tree (grep for RT_STS / PON_KPDPWR / GPIO_IN over every .h
      finds nothing outside EFIPmicPon.h's KPDPWR *reason* bit at :83 is a latch, not a level).
    * The PmicDxe-side protocols the stock ButtonsDxe actually uses
      (PmicGpioProtocol, PmicPONProtocol's real-time IRQ status, the PMIC SDAM
      payload - its strings are "ButtonsInit: failed to locate PmicGpioProtocol"
      and "PollPowerKey: ReadRealTimeIRQStatus failed for Power Button") have no
      DEC entry and no header anywhere in the tree, so they cannot be declared in
      an INF and cannot be called with a correct struct layout.
    * SPMIDxe publishes nothing that this tree names except gEfiKernelProtocolGuid,
      and a raw SPMI read would still need the PON peripheral's register offsets,
      which are absent (above).
    * TLMM: see above, the volume keys are not TLMM pins.

  So this driver does not invent register offsets.  It publishes a correct,
  fully functional EFI_SIMPLE_TEXT_INPUT_PROTOCOL / InputEx pair, and the key source
  it feeds from is UkePmicKey.c in this directory.

  Where the keys actually come from, and why that is legitimate
  ------------------------------------------------------------
  None of the three vendor interfaces above is reachable, but the *hardware* is:

    * the platform memory map already exposes the SPMI PMIC arbiter's address
      window as device, uncacheable MMIO (MemoryMapLib.c:135, "AOSS"
      0x0B000000+0x04000000, covers core 0x0C400000, obsrvr 0x0C440000 and
      chnls 0x0C500000), and MemoryInitPeiLib.c:157 configures the MMU from that
      table before any DXE driver runs;
    * the device tree this firmware is handed at runtime (the 979592-byte blob the
      log calls "UKEMEM: device tree at 0xB2B6B000", i.e. the tablet's own DT with
      the vendor overlay applied) carries the arbiter
      /soc/qcom,spmi@c42d000, the two PMICs behind it, pon_hlos@1300 with
      "qcom,pmk8350-pwrkey" and "qcom,pmk8350-resin", pinctrl@8800 on the
      PMXR2230 and /gpio_key/vol_up with <&pmxr2230_gpios 6 GPIO_ACTIVE_LOW>;
    * public Linux documents the arbiter transaction (drivers/spmi/spmi-pmic-arb.c)
      and the two PMIC registers that carry the key state (PON_RT_STS in
      drivers/input/misc/pm8941-pwrkey.c, RT_STS in
      drivers/pinctrl/qcom/pinctrl-spmi-gpio.c).

  UkePmicKey.c turns that into keys: volume up -> SCAN_UP, volume down ->
  SCAN_DOWN, power -> SCAN_SUSPEND (Menu.c:219-232 reads that as "enter").  Each
  poll is two or three single-byte SPMI reads, every register offset and bit is
  annotated there with the Linux file and line it came from, and the arbiter
  version, the APID map and each peripheral's type/subtype are read back and logged
  before a key is trusted.  It sits behind its own switch (UKE_PMIC_KEYS ->
  PcdUkePmicKeys) so a hardware round can disable it without touching the console
  plumbing.

  Boot safety
  -----------
  Nothing here can stall a boot: there is no loop in the entry point, no timer, and
  no blocking wait.  The hardware is sampled from the WaitForKey notification (which
  ConSplitter drives through gBS->CheckEvent, ConSplitter.c:3448-3481) and from
  ReadKeyStroke when the queue is empty.  Each SPMI read is bounded by the same
  1000 us budget Linux uses (spmi-pmic-arb.c:104), measured against the
  architectural timer, and after three consecutive failures the source disables
  itself.  Every failure path logs and the entry point returns EFI_SUCCESS, so a
  missing PMIC, a missing device tree or an unusable arbiter cannot cost a boot.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/DevicePathLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>

#include <Protocol/DevicePath.h>
#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>
#include <Protocol/EFIPmicPon.h>

#include <Library/PcdLib.h>

#include "UkePmicKey.h"

//
// The UniXNU menu treats SCAN_SUSPEND as "enter" (Menu.c:19-20 defines it,
// Menu.c:232 accepts it), so that is the code the power key has to report.
//
#ifndef SCAN_SUSPEND
#define SCAN_SUSPEND  0x0102
#endif

#define UKE_BUTTONS_KEY_QUEUE      8
#define UKE_BUTTONS_KEY_NOTIFY_MAX 4

//
// The device path the platform declares for the panel keypad.  Same shape as
// KeypadDevicePath (SiliciumPkg/Include/Configuration/BootDevices.h:39-59): one
// hardware vendor node carrying gQcomKeypadDeviceGuid, then the end node.  The
// GUID itself is copied in at runtime from the DEC so there is one definition.
//
typedef struct {
  VENDOR_DEVICE_PATH       Vendor;
  EFI_DEVICE_PATH_PROTOCOL End;
} UKE_KEYPAD_DEVICE_PATH;

typedef struct {
  BOOLEAN                    Used;
  EFI_KEY_DATA               KeyData;
  EFI_KEY_NOTIFY_FUNCTION    Notify;
} UKE_KEY_NOTIFY;

STATIC UKE_KEYPAD_DEVICE_PATH             mKeypadDevicePath;
STATIC EFI_HANDLE                         mKeypadHandle = NULL;

STATIC EFI_SIMPLE_TEXT_INPUT_PROTOCOL     mTextIn;
STATIC EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  mTextInEx;

STATIC EFI_EVENT                          mWaitForKeyEvent;
STATIC EFI_EVENT                          mWaitForKeyExEvent;

STATIC EFI_KEY_DATA                       mKeyQueue[UKE_BUTTONS_KEY_QUEUE];
STATIC UINTN                              mQueueHead;
STATIC UINTN                              mQueueTail;

STATIC UKE_KEY_NOTIFY                     mKeyNotifies[UKE_BUTTONS_KEY_NOTIFY_MAX];

STATIC EFI_QCOM_PMIC_PON_PROTOCOL         *mPonProtocol     = NULL;
STATIC BOOLEAN                            mPonAbsentLogged  = FALSE;
STATIC BOOLEAN                            mPmicKeysLogged   = FALSE;

//
// Key queue
//

STATIC
VOID
UkeButtonsFlushQueue (
  VOID
  )
{
  ZeroMem (mKeyQueue, sizeof (mKeyQueue));
  mQueueHead = 0;
  mQueueTail = 0;
}

STATIC
BOOLEAN
UkeButtonsQueueIsEmpty (
  VOID
  )
{
  return (BOOLEAN)(mQueueHead == mQueueTail);
}

/**
  Hand one key to every registered EFI_SIMPLE_TEXT_INPUT_EX notify that matches it.

  The stock sequence in a SimpleTextInEx producer; SiliciumPkg's PlatformBootManagerLib
  registers a SCAN_UP notify on exactly this device path to arm its "Volume Up ->
  Boot Manager" path (BootManagerLib/BootManager.c:115, KeyCallback.c:76-93), and a
  notify does not consume the key, so the menu still sees it afterwards.
**/
STATIC
VOID
UkeButtonsDispatchNotifies (
  IN EFI_KEY_DATA  *KeyData
  )
{
  UINTN  Index;

  for (Index = 0; Index < UKE_BUTTONS_KEY_NOTIFY_MAX; Index++) {
    if (!mKeyNotifies[Index].Used) {
      continue;
    }

    if ((mKeyNotifies[Index].KeyData.Key.ScanCode   == KeyData->Key.ScanCode) &&
        (mKeyNotifies[Index].KeyData.Key.UnicodeChar == KeyData->Key.UnicodeChar))
    {
      mKeyNotifies[Index].Notify (KeyData);
    }
  }
}

STATIC
VOID
UkeButtonsQueueKey (
  IN EFI_INPUT_KEY  *Key
  )
{
  EFI_KEY_DATA  KeyData;
  UINTN         Next;

  ZeroMem (&KeyData, sizeof (KeyData));
  KeyData.Key = *Key;

  Next = (mQueueTail + 1) % UKE_BUTTONS_KEY_QUEUE;
  if (Next == mQueueHead) {
    //
    // Queue full: drop the oldest stroke rather than the newest one.
    //
    mQueueHead = (mQueueHead + 1) % UKE_BUTTONS_KEY_QUEUE;
  }

  mKeyQueue[mQueueTail] = KeyData;
  mQueueTail            = Next;

  UkeButtonsDispatchNotifies (&KeyData);

  if (mWaitForKeyEvent != NULL) {
    gBS->SignalEvent (mWaitForKeyEvent);
  }

  if (mWaitForKeyExEvent != NULL) {
    gBS->SignalEvent (mWaitForKeyExEvent);
  }
}

STATIC
BOOLEAN
UkeButtonsDequeueKey (
  OUT EFI_KEY_DATA  *KeyData
  )
{
  if (UkeButtonsQueueIsEmpty ()) {
    return FALSE;
  }

  *KeyData   = mKeyQueue[mQueueHead];
  mQueueHead = (mQueueHead + 1) % UKE_BUTTONS_KEY_QUEUE;
  return TRUE;
}

//
// Key source
//

/**
  Report into the panel log whether the one PMIC interface this tree documents is
  present, and what it says about this boot.

  This is deliberately read-only and one-shot: EFI_QCOM_PMIC_PON_PROTOCOL has no
  key-state accessor (Protocol/EFIPmicPon.h:177-183), so GetPonReason is only good
  for "why did this boot happen", which is genuinely useful on a board whose
  failure mode is a black screen.
**/
STATIC
VOID
UkeButtonsProbePon (
  VOID
  )
{
  EFI_STATUS             Status;
  EFI_PM_PON_REASON_TYPE Reason;
  BOOLEAN                WarmReset;

  //
  // This is called from the entry point (where PmicDxe may not have run yet) and again from
  // every poll until it succeeds, so a PON protocol that appears later is still picked up.
  // Once it is found the state is read exactly once - these are SPMI reads and the poll runs on
  // every menu tick.
  //
  if (mPonProtocol != NULL) {
    return;
  }

  Status = gBS->LocateProtocol (&gQcomPmicPonProtocolGuid, NULL, (VOID **)&mPonProtocol);
  if (EFI_ERROR (Status)) {
    mPonProtocol = NULL;
    if (!mPonAbsentLogged) {
      mPonAbsentLogged = TRUE;
      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: %g is not installed yet (%r); retrying on the first key poll\n",
        &gQcomPmicPonProtocolGuid,
        Status
        ));
    }

    return;
  }

  DEBUG ((
    DEBUG_INFO,
    "UkeButtonsDxe: PMIC PON protocol at %p, revision 0x%lx\n",
    mPonProtocol,
    (UINT64)mPonProtocol->Revision
    ));

  ZeroMem (&Reason, sizeof (Reason));
  Status = mPonProtocol->GetPonReason (0, &Reason);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: GetPonReason failed: %r\n", Status));
  } else {
    DEBUG ((
      DEBUG_INFO,
      "UkeButtonsDxe: pon reason hard_reset=%u kpdpwr=%u resin_n/a cblpwr=%u rtc=%u\n",
      (UINT32)Reason.HARD_RESET,
      (UINT32)Reason.KPDPWR,
      (UINT32)Reason.CBLPWR,
      (UINT32)Reason.RTC
      ));
  }

  WarmReset = FALSE;
  Status    = mPonProtocol->WarmResetStatus (0, &WarmReset);
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_INFO, "UkeButtonsDxe: WarmResetStatus failed: %r\n", Status));
  } else {
    DEBUG ((DEBUG_INFO, "UkeButtonsDxe: warm reset = %u\n", (UINT32)WarmReset));
  }
}

/**
  Sample the key hardware and queue whatever it reports.

  Called from the WaitForKey notification and from ReadKeyStroke/ReadKeyStrokeEx
  when the queue is empty, so it runs at most a few times per WaitForEvent and never
  spins.  The actual read is UkePmicKeyPoll() (UkePmicKey.c): two or three bounded
  single-byte SPMI reads, edge-detected, with no key at all being the normal answer.
**/
STATIC
VOID
UkeButtonsSampleHardware (
  VOID
  )
{
  UKE_PMIC_KEY_EVENTS  Events;
  UINTN                Index;

  UkeButtonsProbePon ();

  if (!PcdGetBool (PcdUkePmicKeys)) {
    if (!mPmicKeysLogged) {
      mPmicKeysLogged = TRUE;
      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: PMIC key source switched off (PcdUkePmicKeys = FALSE); "
        "the keypad device is published but no key is produced\n"
        ));
    }

    return;
  }

  ZeroMem (&Events, sizeof (Events));
  UkePmicKeyPoll (&Events);

  for (Index = 0; Index < Events.Count; Index++) {
    UkeButtonsQueueKey (&Events.Keys[Index]);
  }
}

//
// EFI_SIMPLE_TEXT_INPUT_PROTOCOL
//

STATIC
EFI_STATUS
EFIAPI
UkeButtonsReset (
  IN EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  IN BOOLEAN                         ExtendedVerification
  )
{
  UkeButtonsFlushQueue ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UkeButtonsReadKeyStroke (
  IN  EFI_SIMPLE_TEXT_INPUT_PROTOCOL  *This,
  OUT EFI_INPUT_KEY                   *Key
  )
{
  EFI_KEY_DATA  KeyData;

  if (Key == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (UkeButtonsQueueIsEmpty ()) {
    UkeButtonsSampleHardware ();
  }

  if (!UkeButtonsDequeueKey (&KeyData)) {
    return EFI_NOT_READY;
  }

  *Key = KeyData.Key;
  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
UkeButtonsWaitForKey (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UkeButtonsSampleHardware ();

  if (!UkeButtonsQueueIsEmpty ()) {
    gBS->SignalEvent (Event);
  }
}

//
// EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL
//

STATIC
EFI_STATUS
EFIAPI
UkeButtonsResetEx (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN BOOLEAN                            ExtendedVerification
  )
{
  UkeButtonsFlushQueue ();
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UkeButtonsReadKeyStrokeEx (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  OUT EFI_KEY_DATA                       *KeyData
  )
{
  if (KeyData == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  if (UkeButtonsQueueIsEmpty ()) {
    UkeButtonsSampleHardware ();
  }

  if (!UkeButtonsDequeueKey (KeyData)) {
    return EFI_NOT_READY;
  }

  return EFI_SUCCESS;
}

STATIC
VOID
EFIAPI
UkeButtonsWaitForKeyEx (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UkeButtonsSampleHardware ();

  if (!UkeButtonsQueueIsEmpty ()) {
    gBS->SignalEvent (Event);
  }
}

/**
  There is no lock/led state to report, and this driver has no toggles of its own,
  so every key it produces carries a zero EFI_KEY_STATE.  Accepting and ignoring
  SetState keeps callers that always set it (a common pattern) working.
**/
STATIC
EFI_STATUS
EFIAPI
UkeButtonsSetState (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN UINT8                              *KeyToggleState
  )
{
  if (KeyToggleState == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
UkeButtonsRegisterKeyNotify (
  IN  EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN  EFI_KEY_DATA                       *KeyData,
  IN  EFI_KEY_NOTIFY_FUNCTION            KeyNotificationFunction,
  OUT VOID                               **NotifyHandle
  )
{
  UINTN  Index;

  if ((KeyData == NULL) || (KeyNotificationFunction == NULL) || (NotifyHandle == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  for (Index = 0; Index < UKE_BUTTONS_KEY_NOTIFY_MAX; Index++) {
    if (!mKeyNotifies[Index].Used) {
      mKeyNotifies[Index].Used     = TRUE;
      mKeyNotifies[Index].KeyData  = *KeyData;
      mKeyNotifies[Index].Notify   = KeyNotificationFunction;
      *NotifyHandle                = (VOID *)&mKeyNotifies[Index];
      return EFI_SUCCESS;
    }
  }

  return EFI_OUT_OF_RESOURCES;
}

STATIC
EFI_STATUS
EFIAPI
UkeButtonsUnregisterKeyNotify (
  IN EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL  *This,
  IN VOID                               *NotificationHandle
  )
{
  UINTN           Index;
  UKE_KEY_NOTIFY  *Entry;

  if (NotificationHandle == NULL) {
    return EFI_INVALID_PARAMETER;
  }

  for (Index = 0; Index < UKE_BUTTONS_KEY_NOTIFY_MAX; Index++) {
    Entry = &mKeyNotifies[Index];
    if (Entry->Used && ((VOID *)Entry == NotificationHandle)) {
      ZeroMem (Entry, sizeof (*Entry));
      return EFI_SUCCESS;
    }
  }

  return EFI_INVALID_PARAMETER;
}

//
// Entry point
//

STATIC
VOID
UkeButtonsBuildDevicePath (
  VOID
  )
{
  ZeroMem (&mKeypadDevicePath, sizeof (mKeypadDevicePath));

  mKeypadDevicePath.Vendor.Header.Type    = HARDWARE_DEVICE_PATH;
  mKeypadDevicePath.Vendor.Header.SubType = HW_VENDOR_DP;
  mKeypadDevicePath.Vendor.Header.Length[0] = (UINT8)(sizeof (VENDOR_DEVICE_PATH) & 0xFF);
  mKeypadDevicePath.Vendor.Header.Length[1] = (UINT8)((sizeof (VENDOR_DEVICE_PATH) >> 8) & 0xFF);
  CopyGuid (&mKeypadDevicePath.Vendor.Guid, &gQcomKeypadDeviceGuid);

  mKeypadDevicePath.End.Type      = END_DEVICE_PATH_TYPE;
  mKeypadDevicePath.End.SubType   = END_ENTIRE_DEVICE_PATH_SUBTYPE;
  mKeypadDevicePath.End.Length[0] = (UINT8)(END_DEVICE_PATH_LENGTH & 0xFF);
  mKeypadDevicePath.End.Length[1] = (UINT8)((END_DEVICE_PATH_LENGTH >> 8) & 0xFF);
}

EFI_STATUS
EFIAPI
UkeButtonsDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;

  UkeButtonsBuildDevicePath ();
  UkeButtonsFlushQueue ();
  ZeroMem (mKeyNotifies, sizeof (mKeyNotifies));

  mTextIn.Reset         = UkeButtonsReset;
  mTextIn.ReadKeyStroke = UkeButtonsReadKeyStroke;

  mTextInEx.Reset               = UkeButtonsResetEx;
  mTextInEx.ReadKeyStrokeEx     = UkeButtonsReadKeyStrokeEx;
  mTextInEx.SetState            = UkeButtonsSetState;
  mTextInEx.RegisterKeyNotify   = UkeButtonsRegisterKeyNotify;
  mTextInEx.UnregisterKeyNotify = UkeButtonsUnregisterKeyNotify;

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_NOTIFY,
                  UkeButtonsWaitForKey,
                  &mTextIn,
                  &mWaitForKeyEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UkeButtonsDxe: CreateEvent (WaitForKey) failed: %r\n", Status));
    mWaitForKeyEvent = NULL;
    return EFI_SUCCESS;
  }

  mTextIn.WaitForKey = mWaitForKeyEvent;

  Status = gBS->CreateEvent (
                  EVT_NOTIFY_WAIT,
                  TPL_NOTIFY,
                  UkeButtonsWaitForKeyEx,
                  &mTextInEx,
                  &mWaitForKeyExEvent
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UkeButtonsDxe: CreateEvent (WaitForKeyEx) failed: %r\n", Status));
    mWaitForKeyExEvent = NULL;
    return EFI_SUCCESS;
  }

  mTextInEx.WaitForKeyEx = mWaitForKeyExEvent;

  //
  // One handle: the keypad device path (which is what makes ConPlatform mark it as a
  // console-in device, ConPlatform.c:263-270) plus both input protocols.  With
  // PcdConInConnectOnDemand = TRUE (SiliciumPkg.dsc.inc:102) BDS connects it lazily,
  // on the first WaitForKey, exactly like the stock key driver
  // (BootManager.c:51-52 puts this path in the ConIn variable).
  //
  Status = gBS->InstallMultipleProtocolInterfaces (
                  &mKeypadHandle,
                  &gEfiDevicePathProtocolGuid,
                  &mKeypadDevicePath,
                  &gEfiSimpleTextInProtocolGuid,
                  &mTextIn,
                  &gEfiSimpleTextInputExProtocolGuid,
                  &mTextInEx,
                  NULL
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UkeButtonsDxe: InstallMultipleProtocolInterfaces failed: %r\n", Status));
    mKeypadHandle = NULL;
    return EFI_SUCCESS;
  }

  DEBUG ((
    DEBUG_INFO,
    "UkeButtonsDxe: keypad device published on %g (handle %p)\n",
    &gQcomKeypadDeviceGuid,
    mKeypadHandle
    ));

  //
  // Ask about the one PMIC interface this tree documents right away.  At dispatch time
  // PmicDxe has usually not run yet, so this normally reports "not installed yet"; the probe
  // runs again from every poll and reports the PON state once it is there.
  //
  UkeButtonsProbePon ();

  //
  // Describe the SPMI/PMIC key source once, here, at TPL_APPLICATION: the entry argument
  // HOB with the device tree is already in place, and doing it now keeps the device-tree
  // walk out of the WaitForKey notification.  Everything it cannot find is logged there
  // and costs nothing afterwards; see UkePmicKey.c for what it looks for and why.
  //
  if (PcdGetBool (PcdUkePmicKeys)) {
    UkePmicKeyInit ();
  }

  return EFI_SUCCESS;
}
