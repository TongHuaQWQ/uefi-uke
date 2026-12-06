/** @file
  UkePmicKey - read the volume and power keys of the Xiaomi Pad 7 (uke, SM7675)
  from the PMK8550 / PMXR2230 over SPMI, for UkeButtonsDxe.

  Everything here is derived from two documented sources and nothing is invented:

    * where the keys are (which PMIC, which peripheral, which bit, which polarity,
      which Linux key code) comes from the *live* device tree this firmware is
      handed at runtime, which is the tablet's own DT with the vendor overlay
      applied: it carries /soc/qcom,spmi@c42d000 ("qcom,spmi-pmic-arb"),
      qcom,pmk8550@0/pon_hlos@1300/{pwrkey,resin} ("qcom,pmk8350-pwrkey",
      "qcom,pmk8350-resin"), qcom,pmxr2230@1/pinctrl@8800 ("qcom,pmxr2230-gpio")
      and the /gpio_key node whose vol_up child is
      <&pmxr2230_gpios 6 GPIO_ACTIVE_LOW> - a 1-based pad cell, so that key lives in
      pinctrl@8800's pad 5, register block 0x8D00, RT_STS 0x8D10, because Linux's
      of_xlate subtracts PMIC_GPIO_PHYSICAL_OFFSET (pinctrl-spmi-gpio.c:786, :112).
      See the write-up for the dump.
    * the register offsets inside the SPMI PMIC arbiter and inside the PMIC
      peripherals come from public Linux: drivers/spmi/spmi-pmic-arb.c,
      drivers/input/misc/pm8941-pwrkey.c and
      drivers/pinctrl/qcom/pinctrl-spmi-gpio.c.  Every constant below names the
      file and line it was taken from.

  Why this is the only path that exists on this board: no vendor DXE driver that
  could read a PMIC register is in the image at all (the firmware log lists every
  loaded image and PmicDxe / SPMIDxe / TLMMDxe are not among them), the vendor
  protocols the stock ButtonsDxe wants (PmicGpioProtocol / PmicPONProtocol /
  PmicSdamProtocol) have no DEC entry and no header anywhere in this tree, and
  EFI_QCOM_PMIC_PON_PROTOCOL exposes no key state (EFIPmicPon.h:177-183).  The
  arbiter itself, however, is memory-mapped dirt cheap: Platforms/Xiaomi/ukePkg/
  Library/MemoryMapLib/MemoryMapLib.c:135 already exposes 0x0B000000+0x04000000
  as device, uncacheable MMIO ("AOSS"), which contains every arbiter window this
  file touches, and MemoryInitPeiLib.c:157 feeds that table straight into
  ArmConfigureMmu().  So a read is: write a command word, poll a status word, read
  a data word - all of it bounded, none of it able to block a boot.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef UKE_PMIC_KEY_H_
#define UKE_PMIC_KEY_H_

#include <Uefi.h>
#include <Protocol/SimpleTextIn.h>

//
// At most three keys exist on this board (power, volume down, volume up); the
// fourth slot is slack.
//
#define UKE_PMIC_KEY_MAX  4

typedef struct {
  EFI_INPUT_KEY    Keys[UKE_PMIC_KEY_MAX];
  UINTN            Count;
} UKE_PMIC_KEY_EVENTS;

/**
  Probe the SPMI arbiter, the PMICs and the three keys, once.

  Safe to call repeatedly: after the first call the state is either "ready" or
  "disabled" and later calls return immediately.  Never returns an error and never
  touches hardware it could not find.
**/
VOID
UkePmicKeyInit (
  VOID
  );

/**
  Read the keys and return the ones that went down since the previous call.

  A failed or absent source returns EFI_SUCCESS with Count == 0; callers must not
  treat "no key" as an error.
**/
VOID
UkePmicKeyPoll (
  OUT UKE_PMIC_KEY_EVENTS  *Events
  );

#endif /* UKE_PMIC_KEY_H_ */
