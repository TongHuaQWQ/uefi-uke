/** @file
  UkePmicKey - read the volume and power keys of the Xiaomi Pad 7 (uke, SM7675)
  from the PMK8550 and PMXR2230 over SPMI.

  See UkePmicKey.h for why this is the only reachable path.  Every constant in this
  file has one of two provenances, marked at the point of use:

   [DT]  read from the live device tree at runtime.  No PMIC address, no slave id,
         no GPIO number and no key code is hardcoded; the tree carries all of it.
         One conversion is needed between the tree's numbering and the register map -
         a "gpios" cell counts pads from 1, the peripheral blocks count from 0, and
         Linux subtracts the difference in of_xlate rather than in the address
         arithmetic; see UKE_GPIO_PHYSICAL_OFFSET below.
   [LX]  copied from public Linux v6.12 with file:line:
           drivers/spmi/spmi-pmic-arb.c              - the SPMI arbiter
           drivers/input/misc/pm8941-pwrkey.c        - the PON power/resin keys
           drivers/pinctrl/qcom/pinctrl-spmi-gpio.c  - the PMIC GPIO key
           include/uapi/linux/input-event-codes.h    - KEY_* values
           include/dt-bindings/gpio/gpio.h           - GPIO_ACTIVE_*

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/FdtLib.h>
#include <Library/HobLib.h>
#include <Library/IoLib.h>
#include <Library/TimerLib.h>

#include <Protocol/SimpleTextIn.h>
#include <Protocol/SimpleTextInEx.h>

#include "UkePmicKey.h"

#ifndef SCAN_SUSPEND
#define SCAN_SUSPEND  0x0102
#endif

#define UKE_ARB_MAX   2
#define UKE_PMIC_MAX  10

//
// SPMI PMIC arbiter registers - [LX] drivers/spmi/spmi-pmic-arb.c
//
#define UKE_ARB_REG_VERSION    0x0000   /* PMIC_ARB_VERSION,    spmi-pmic-arb.c:23 */
#define UKE_ARB_REG_FEATURES   0x0004   /* PMIC_ARB_FEATURES,   spmi-pmic-arb.c:30 */
#define UKE_ARB_REG_FEATURES1  0x0008   /* PMIC_ARB_FEATURES1,  spmi-pmic-arb.c:33 */
#define UKE_ARB_FEATURES_MASK  0x7FF    /* ..._PERIPH_MASK,     spmi-pmic-arb.c:31 */
#define UKE_ARB_REG_CMD        0x0000   /* PMIC_ARB_CMD,        spmi-pmic-arb.c:36 */
#define UKE_ARB_REG_STATUS     0x0008   /* PMIC_ARB_STATUS,     spmi-pmic-arb.c:38 */
#define UKE_ARB_REG_RDATA0     0x0018   /* PMIC_ARB_RDATA0,     spmi-pmic-arb.c:41 */

//
// Channel status bits - [LX] spmi-pmic-arb.c:62-67
//
#define UKE_ARB_STS_DONE       0x01
#define UKE_ARB_STS_FAILURE    0x02
#define UKE_ARB_STS_DENIED     0x04
#define UKE_ARB_STS_DROPPED    0x08

//
// Command word: (opc << 27) | ((addr & 0xff) << 4) | (bc & 0x7), i.e.
// pmic_arb_fmt_cmd_v2() [LX] spmi-pmic-arb.c:1432-1435, with one byte of data
// (bc = 0) and PMIC_ARB_OP_READ = 15 [LX] spmi-pmic-arb.c:86.
//
#define UKE_ARB_OP_READ        15
#define UKE_ARB_TIMEOUT_US     1000     /* PMIC_ARB_TIMEOUT_US, spmi-pmic-arb.c:104 */

//
// Version thresholds [LX] spmi-pmic-arb.c:24-27.  Only v5 and v7 are implemented:
// those are the two whose observer addressing and APID map offset this file can
// cite exactly.  Anything else is logged and left alone.
//
#define UKE_ARB_VERSION_V5_MIN 0x50000000
#define UKE_ARB_VERSION_V7_MIN 0x70000000

//
// APID -> PPID map and observer channel addressing [LX] spmi-pmic-arb.c
//   v5 map offset = 0x900 + 4*apid                     (:1550-1553)
//   v5 obs offset = 0x10000*ee + 0x80*apid             (:1317-1319)
//   v7 map offset = 0x2000 + 4*apid                    (:1555-1558)
//   v7 obs offset = 0x8000*ee + 0x20*apid              (:1405-1407)
//   map entry: PPID = (regval >> 8) & 0xFFF            (:1197)
// The APID in both formulas is absolute: the map loop stores the absolute index
// (:1211, :1230) and observer offsets are computed from it (:1401-1406).
//
#define UKE_ARB_MAP_OFFSET_V5  0x0900
#define UKE_ARB_MAP_OFFSET_V7  0x2000
#define UKE_ARB_OBS_STRIDE_V5  0x80
#define UKE_ARB_OBS_EE_V5      0x10000
#define UKE_ARB_OBS_STRIDE_V7  0x20
#define UKE_ARB_OBS_EE_V7      0x8000
#define UKE_ARB_PPID_MASK      0xFFF    /* PMIC_ARB_PPID_MASK,  spmi-pmic-arb.c:108 */
#define UKE_ARB_APID_MAX       1024     /* PMIC_ARB_MAX_PERIPHS_V7, :103 */

//
// PON peripheral - [LX] drivers/input/misc/pm8941-pwrkey.c
//
#define UKE_PON_REG_SUBTYPE     0x05    /* PON_SUBTYPE,             :23 */
#define UKE_PON_REG_RT_STS      0x10    /* PON_RT_STS,              :33 */
#define UKE_PON_BIT_KPDPWR      0x01    /* PON_KPDPWR_N_SET,        :34 */
#define UKE_PON_BIT_RESIN       0x02    /* PON_RESIN_N_SET,         :35 */
#define UKE_PON_BIT_GEN3_RESIN  0x40    /* PON_GEN3_RESIN_N_SET,    :36 */
#define UKE_PON_BIT_GEN3_KPDPWR 0x80    /* PON_GEN3_KPDPWR_N_SET,   :37 */

//
// PMIC GPIO peripheral - [LX] drivers/pinctrl/qcom/pinctrl-spmi-gpio.c
//
#define UKE_GPIO_ADDR_RANGE     0x100   /* PMIC_GPIO_ADDRESS_RANGE, :28 (see :1117) */
#define UKE_GPIO_REG_TYPE       0x04    /* PMIC_GPIO_REG_TYPE,      :31 */
#define UKE_GPIO_REG_SUBTYPE    0x05    /* PMIC_GPIO_REG_SUBTYPE,   :32 */
#define UKE_GPIO_TYPE_VALUE     0x10    /* PMIC_GPIO_TYPE,          :33 */
#define UKE_GPIO_REG_RT_STS     0x10    /* PMIC_MPP_REG_RT_STS,     :45 */
#define UKE_GPIO_RT_STS_BIT     0x01    /* ..._RT_STS_VAL_MASK,     :46 */

//
// The pad number a device tree GPIO specifier carries is 1-based, the register
// block index is 0-based, and Linux converts between them in exactly one place:
//     return gpio_desc->args[0] - PMIC_GPIO_PHYSICAL_OFFSET;
// [LX] pinctrl-spmi-gpio.c:786, with PMIC_GPIO_PHYSICAL_OFFSET 1 at :112.  The
// pinctrl side agrees: the group named "gpio6" is pctrldesc->pins[5]
// (:1114-1115 name/number over pmic_gpio_groups[] :204-210, group index == pin
// :253-270), and the debug dump prints "gpio%d: pin + PMIC_GPIO_PHYSICAL_OFFSET"
// (:675).  Reading <cell> * 0x100, i.e. skipping the subtraction, lands one pad
// high - for /gpio_key/vol_up that is pad 6, which this tree configures as
// "sys_therm_2_gpio7" (bias-high-impedance, a thermistor), a pin whose RT_STS
// cannot move when the key is pressed.
//
#define UKE_GPIO_PHYSICAL_OFFSET 1

//
// The control registers of one pad, all readable.  Linux derives the pad's
// direction, pull and power source from exactly these registers [LX]
// pinctrl-spmi-gpio.c:884-929 and only trusts RT_STS when the pad is an enabled
// digital input (:752-762).  The direction field depends on the pad's subtype:
//   non-LV/MV  MODE_CTL[6:4]   (:889-891)
//   LV/MV      MODE_CTL[1:0]   (:881, mask PMIC_GPIO_REG_LV_MV_MODE_DIR_MASK 0x3 at :69)
// and for LV/MV the mode number is written into MODE_CTL verbatim, with no function
// bits (:619-627), because the output source lives in a separate register (:870-877).
//
#define UKE_GPIO_REG_MODE_CTL      0x40 /* PMIC_GPIO_REG_MODE_CTL,             :49 */
#define UKE_GPIO_REG_DIG_VIN       0x41 /* PMIC_GPIO_REG_DIG_VIN_CTL,          :50 */
#define UKE_GPIO_REG_DIG_PULL      0x42 /* PMIC_GPIO_REG_DIG_PULL_CTL,         :51 */
#define UKE_GPIO_REG_DIG_IN        0x43 /* PMIC_GPIO_REG_DIG_IN_CTL,           :53 */
#define UKE_GPIO_REG_EN_CTL        0x46 /* PMIC_GPIO_REG_EN_CTL,               :55 */
#define UKE_GPIO_MODE_DIR_SHIFT    4    /* PMIC_GPIO_REG_MODE_DIR_SHIFT,       :62 */
#define UKE_GPIO_MODE_DIR_MASK     0x7  /* PMIC_GPIO_REG_MODE_DIR_MASK,        :63 */
#define UKE_GPIO_LV_MV_DIR_MASK    0x3  /* PMIC_GPIO_REG_LV_MV_MODE_DIR_MASK,  :69 */
#define UKE_GPIO_MODE_DIGITAL_IN   0    /* PMIC_GPIO_MODE_DIGITAL_INPUT,       :65 */
#define UKE_GPIO_MODE_DIGITAL_OUT  1    /* PMIC_GPIO_MODE_DIGITAL_OUTPUT,      :66 */
#define UKE_GPIO_MODE_DIGITAL_IO   2    /* PMIC_GPIO_MODE_DIGITAL_INPUT_OUTPUT,:67 */
#define UKE_GPIO_MODE_ANALOG       3    /* PMIC_GPIO_MODE_ANALOG_PASS_THRU,    :68 */
#define UKE_GPIO_EN_MASTER         0x80 /* 1 << PMIC_GPIO_REG_MASTER_EN_SHIFT, :110 */
#define UKE_GPIO_LV_MV_DTEST_IN    0x80 /* PMIC_GPIO_LV_MV_DIG_IN_DTEST_EN,    :88 */

//
// Pull strength field [2:0] of DIG_PULL_CTL [LX] :75-80.  The bias names are the
// debug table's own order (:661-666: 30uA, 1.5uA, 31.5uA, 1.5uA+30uA, down, none),
// which is the enum order of qcom,pmic-gpio.h, and "pull-up" is that first entry
// (:510 sets PMIC_GPIO_PULL_UP_30 for PIN_CONFIG_BIAS_PULL_UP).
//
#define UKE_GPIO_PULL_UP_30        0    /* PMIC_GPIO_PULL_UP_30   = biases[0], :510/:661 */
#define UKE_GPIO_PULL_DOWN         4    /* PMIC_GPIO_PULL_DOWN,          :79, :662 */
#define UKE_GPIO_PULL_DISABLE      5    /* PMIC_GPIO_PULL_DISABLE,       :80, :662 */

//
// Subtypes an LV/MV pad reports [LX] :40-43; the four that set pad->lv_mv_type
// (:843-861), which is what changes the direction encoding above.
//
#define UKE_GPIO_SUBTYPE_LV_MIN    0x10 /* PMIC_GPIO_SUBTYPE_GPIO_LV,      :40 */
#define UKE_GPIO_SUBTYPE_LV_MAX    0x13 /* PMIC_GPIO_SUBTYPE_GPIO_MV_VIN3, :43 */

//
// SPMI write path - [LX] drivers/spmi/spmi-pmic-arb.c.  A write uses a different
// channel than a read: the read/write channels live in the "chnls" window at
// 0x1000*apid on v7 (:1420) and 0x10000*apid on v5 (:1332), while reads use the
// observer window (:1403-1406).  The data byte goes to WDATA0 (:39, :511) before the
// command word, and the opcode is PMIC_ARB_OP_WRITE = 14 (:85), formatted by the same
// pmic_arb_fmt_cmd_v2() the read uses (:1432-1435).
//
// Whether this EE may write at all is decided by the APID ownership table, not by us:
// write_ee comes from cnfg + 4*(apid - base_apid) masked with 0x7 (:59, :1201,
// :1570-1576) and a mismatch is "disallowed SPMI write" (:1325, :1416).
//
#define UKE_ARB_REG_WDATA0      0x0010  /* PMIC_ARB_WDATA0,                 :39 */
#define UKE_ARB_OP_WRITE        14      /* PMIC_ARB_OP_WRITE,               :85 */
#define UKE_ARB_RW_STRIDE_V7    0x1000  /* pmic_arb_offset_v7 RW channel,   :1420 */
#define UKE_ARB_RW_STRIDE_V5    0x10000 /* pmic_arb_offset_v5 RW channel,   :1332 */
#define UKE_ARB_RW_STRIDE_MAX   0x20000 /* bound on 0x10000*apid for v5 */
#define UKE_ARB_OWNER_MASK      0x7     /* SPMI_OWNERSHIP_PERIPH2OWNER,     :59 */
#define UKE_ARB_OWNER_OFF_V2    0x0700  /* pmic_arb_apid_owner_v2 base,     :1562 */
#define UKE_ARB_OWNER_STRIDE    0x0004  /* ... and its stride,              :1564 */
#define UKE_ARB_APID_BASE_MAX   0x400   /* sanity bound for (apid - base_apid) */

//
// The sweep walks every pad of the controller so that the log shows which one
// actually moves; 16 covers every PMIC GPIO block this SoC's PMICs instantiate
// (pmic_gpio_groups[] runs to gpio36 [LX] :204-210, but pads past the block simply
// have no SPMI peripheral and read as "-").
//
#define UKE_GPIO_SWEEP_PINS      16

//
// Delta sweeps re-read the same table to catch a key that is held *after* the
// baseline was taken.  Bounded: four of them, at 2, 4, 8 and 16 seconds after init,
// after which the key source is silent again for the rest of the boot.
//
#define UKE_SWEEP_PHASE_MAX      4
#define UKE_SWEEP_FIRST_SECONDS  2

#define UKE_GPIO_CTRL_MAX  4
#define UKE_PON_MAX        4

//
// Linux key codes carried by the device tree, and the DT GPIO flag word:
//   KEY_VOLUMEDOWN 114, KEY_VOLUMEUP 115, KEY_POWER 116
//     [LX] include/uapi/linux/input-event-codes.h:189-191
//   GPIO_ACTIVE_HIGH 0, GPIO_ACTIVE_LOW 1
//     [LX] include/dt-bindings/gpio/gpio.h:14-15
//
#define UKE_LINUX_KEY_VOLUMEDOWN  114
#define UKE_LINUX_KEY_VOLUMEUP    115
#define UKE_LINUX_KEY_POWER       116
#define UKE_GPIO_ACTIVE_LOW       1

//
// A source that starts failing is abandoned after this many consecutive
// transaction failures, so a PMIC that stops answering costs at most this many
// polls and then nothing at all.
//
#define UKE_SPMI_FAILURE_LIMIT  3

typedef enum {
  UkeKeyStateUninitialised = 0,
  UkeKeyStateReady,
  UkeKeyStateDisabled
} UKE_KEY_STATE;

typedef struct {
  UINTN     CoreBase;
  UINT32    CoreSize;
  UINTN     ObsBase;
  UINT32    ObsSize;
  UINTN     ChnlsBase;      /* "chnls": the read/write channels [LX] :1131 */
  UINT32    ChnlsSize;
  UINTN     CnfgBase;       /* "cnfg": the APID ownership table [LX] :1562 */
  UINT32    CnfgSize;
  UINT32    Ee;
  UINT32    Version;
  UINT32    MapOffset;
  UINT32    BaseApid;
  UINT32    ApidCount;
} UKE_SPMI_ARB;

typedef struct {
  INT32     Node;
  UINT8     Sid;
  UINTN     ArbIndex;
} UKE_PMIC_ENTRY;

typedef struct {
  BOOLEAN     Used;
  UINTN       ArbIndex;
  UINT8       Sid;
  UINT16      Address;      /* the PMIC register to read: <peripheral>_RT_STS */
  UINT8       Bit;          /* bit inside it that carries this key */
  BOOLEAN     ActiveLow;    /* TRUE when the key reads as pressed on a 0 bit */
  UINT16      ScanCode;     /* EFI scan code to hand to the console */
  UINT32      LinuxCode;    /* linux,code from the tree, for the log */
  CONST CHAR8 *Kind;        /* "pon" or "gpio" */
  BOOLEAN     LastPressed;
  UINT8       Baseline;     /* the byte the startup sweep read */
  BOOLEAN     BaselineValid;
} UKE_PMIC_KEY_SLOT;

/**
  What the device tree asks of one pad, taken from the pinctrl state the key names
  (gpio-keys -> pinctrl-0 -> the state node whose "pins" names this pad).  This is the
  same property set Linux applies through pinconf [LX] pinctrl-spmi-gpio.c:500-560, so
  turning the pad on from here cannot disagree with the tree.
**/
typedef struct {
  BOOLEAN     Found;              /* some state node names this pad */
  BOOLEAN     InputEnable;        /* "input-enable" */
  BOOLEAN     PullUp;             /* "bias-pull-up" */
  BOOLEAN     HighZ;              /* "bias-high-impedance" */
  BOOLEAN     NormalFunc;         /* function is "normal" (or absent) */
  BOOLEAN     PowerSourceValid;   /* "power-source" present */
  UINT32      PowerSource;
} UKE_PAD_STATE;

/**
  One PMIC GPIO controller that a gpio-keys entry resolved to, kept for the startup
  register sweep.

  Every field is either what the device tree said or what the controller answered
  when it was probed, so the sweep can print "this is what the driver decided, and
  these are the raw bytes behind it" without re-deriving anything.
**/
typedef struct {
  BOOLEAN     Used;
  UINTN       ArbIndex;
  UINT8       Sid;
  UINT32      Base;                            /* the pinctrl@... "reg" cell 0 */
  UINT32      PinCell;                         /* the "gpios" cell as written: 1-based */
  UINT32      Pad;                             /* PinCell - UKE_GPIO_PHYSICAL_OFFSET */
  UINT32      Flags;                           /* the raw flag cell (GPIO_ACTIVE_*) */
  UINT32      Address;                         /* Base + 0x100*Pad + RT_STS */
  UINT8       Type;                            /* read back from Pad + 0x04 */
  UINT8       Subtype;                         /* read back from Pad + 0x05 */
  BOOLEAN     InputReady;                      /* TRUE once the pad is a digital input */
  UKE_PAD_STATE PadState;                      /* what the tree asks of this pad */
  UINT8       RtSts[UKE_GPIO_SWEEP_PINS];      /* baseline RT_STS per pad */
  BOOLEAN     RtStsValid[UKE_GPIO_SWEEP_PINS];
} UKE_GPIO_CTRL_SLOT;


/**
  One PON peripheral, kept for the same sweep so the log compares the two known-good
  keys against the GPIO one on the same terms.
**/
typedef struct {
  BOOLEAN     Used;
  UINTN       ArbIndex;
  UINT8       Sid;
  UINT32      Base;
  UINT8       Subtype;
  UINT8       RtSts;
  BOOLEAN     RtStsValid;
} UKE_PON_SLOT;

STATIC UKE_SPMI_ARB       mArb[UKE_ARB_MAX];
STATIC UINTN              mArbCount;
STATIC UKE_PMIC_ENTRY     mPmic[UKE_PMIC_MAX];
STATIC UINTN              mPmicCount;
STATIC UKE_PMIC_KEY_SLOT  mKey[UKE_PMIC_KEY_MAX];
STATIC UINTN              mKeyCount;
STATIC UINTN              mConsecutiveFailures;
STATIC UKE_KEY_STATE      mKeyState = UkeKeyStateUninitialised;

STATIC UKE_GPIO_CTRL_SLOT mGpioCtrl[UKE_GPIO_CTRL_MAX];
STATIC UINTN              mGpioCtrlCount;
STATIC UKE_PON_SLOT       mPon[UKE_PON_MAX];
STATIC UINTN              mPonCount;

//
// Sweep bookkeeping: a baseline taken during init, then at most
// UKE_SWEEP_PHASE_MAX delta sweeps on the poll path, then silence.
//
STATIC UINTN              mSweepPhases;
STATIC UINT64             mSweepStart;
STATIC UINT64             mSweepPerSecond;
STATIC BOOLEAN            mSweepBaselineDone;

//
// Device-tree helpers
//

STATIC
EFI_STATUS
UkeFdtCell (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *PropName,
  IN  UINTN        Index,
  OUT UINT32       *Value
  )
{
  CONST UINT32  *Prop;
  INT32         Length;

  if (Node < 0) {
    return EFI_NOT_FOUND;
  }

  Prop = FdtGetProp (Fdt, Node, PropName, &Length);
  if ((Prop == NULL) || (Length <= 0)) {
    return EFI_NOT_FOUND;
  }

  if (((Index + 1) * sizeof (UINT32)) > (UINTN)Length) {
    return EFI_NOT_FOUND;
  }

  *Value = Fdt32ToCpu (ReadUnaligned32 (&Prop[Index]));
  return EFI_SUCCESS;
}

STATIC
UINTN
UkeFdtCellCount (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *PropName
  )
{
  INT32  Length;

  if (Node < 0) {
    return 0;
  }

  FdtGetProp (Fdt, Node, PropName, &Length);
  if (Length <= 0) {
    return 0;
  }

  return (UINTN)Length / sizeof (UINT32);
}

/**
  TRUE when the property exists at all.  A pinctrl state property such as
  "input-enable" carries no value, so presence is the datum, not the length.
**/
STATIC
BOOLEAN
UkeFdtHasProp (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *PropName
  )
{
  INT32  Length;

  if (Node < 0) {
    return FALSE;
  }

  Length = 0;
  return (BOOLEAN)(FdtGetProp (Fdt, Node, PropName, &Length) != NULL);
}

STATIC
BOOLEAN
UkeFdtHasCompatible (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Compatible
  )
{
  CONST CHAR8  *Prop;
  INT32        Length;
  UINTN        Offset;

  if (Node < 0) {
    return FALSE;
  }

  Prop = FdtGetProp (Fdt, Node, "compatible", &Length);
  if ((Prop == NULL) || (Length <= 0)) {
    return FALSE;
  }

  Offset = 0;
  while (Offset < (UINTN)Length) {
    if (AsciiStrCmp (Prop + Offset, Compatible) == 0) {
      return TRUE;
    }

    Offset += AsciiStrLen (Prop + Offset) + 1;
  }

  return FALSE;
}

STATIC
INT32
UkeFdtFindCompatible (
  IN CONST VOID   *Fdt,
  IN INT32        Node,
  IN CONST CHAR8  *Compatible
  )
{
  INT32  Child;
  INT32  Found;

  if (Node < 0) {
    return -1;
  }

  if (UkeFdtHasCompatible (Fdt, Node, Compatible)) {
    return Node;
  }

  for (Child = FdtFirstSubnode (Fdt, Node); Child >= 0; Child = FdtNextSubnode (Fdt, Child)) {
    Found = UkeFdtFindCompatible (Fdt, Child, Compatible);
    if (Found >= 0) {
      return Found;
    }
  }

  return -1;
}

STATIC
BOOLEAN
UkeFdtContains (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN INT32       Target
  )
{
  INT32  Child;

  if ((Node < 0) || (Target < 0)) {
    return FALSE;
  }

  if (Node == Target) {
    return TRUE;
  }

  for (Child = FdtFirstSubnode (Fdt, Node); Child >= 0; Child = FdtNextSubnode (Fdt, Child)) {
    if (UkeFdtContains (Fdt, Child, Target)) {
      return TRUE;
    }
  }

  return FALSE;
}

STATIC
INT32
UkeFdtPhandle (
  IN CONST VOID  *Fdt,
  IN INT32       Node,
  IN UINT32      Phandle
  )
{
  UINT32  Value;
  INT32   Child;
  INT32   Found;

  if (Node < 0) {
    return -1;
  }

  if (!EFI_ERROR (UkeFdtCell (Fdt, Node, "phandle", 0, &Value)) ||
      !EFI_ERROR (UkeFdtCell (Fdt, Node, "linux,phandle", 0, &Value)))
  {
    if (Value == Phandle) {
      return Node;
    }
  }

  for (Child = FdtFirstSubnode (Fdt, Node); Child >= 0; Child = FdtNextSubnode (Fdt, Child)) {
    Found = UkeFdtPhandle (Fdt, Child, Phandle);
    if (Found >= 0) {
      return Found;
    }
  }

  return -1;
}

/**
  Resolve one named window of a node's "reg" property.

  The cell count per entry is derived from the property length divided by the
  number of "reg-names", which is the only thing that settles it without a parent
  pointer: this tree's arbiter node has five names and ten cells, i.e. one address
  cell and one size cell per window.
**/
STATIC
EFI_STATUS
UkeFdtRegNamed (
  IN  CONST VOID   *Fdt,
  IN  INT32        Node,
  IN  CONST CHAR8  *Name,
  OUT UINT64       *Address,
  OUT UINT64       *Size
  )
{
  CONST CHAR8  *Names;
  INT32        NamesLength;
  UINTN        NameCount;
  UINTN        NameIndex;
  UINTN        Offset;
  UINTN        Cells;
  UINTN        Stride;
  UINT32       Low;
  UINT32       High;

  Names = FdtGetProp (Fdt, Node, "reg-names", &NamesLength);
  if ((Names == NULL) || (NamesLength <= 0)) {
    return EFI_NOT_FOUND;
  }

  NameCount = 0;
  Offset    = 0;
  NameIndex = MAX_UINTN;
  while (Offset < (UINTN)NamesLength) {
    if (AsciiStrCmp (Names + Offset, Name) == 0) {
      NameIndex = NameCount;
    }

    NameCount++;
    Offset += AsciiStrLen (Names + Offset) + 1;
  }

  if (NameIndex == MAX_UINTN) {
    return EFI_NOT_FOUND;
  }

  Cells = UkeFdtCellCount (Fdt, Node, "reg");
  if ((Cells == 0) || ((Cells % NameCount) != 0)) {
    return EFI_UNSUPPORTED;
  }

  Stride = Cells / NameCount;
  if (Stride != 2) {
    //
    // A 64-bit address + 64-bit size layout puts the high address cell first; that
    // shape does not occur in this tree, so it is refused rather than guessed at.
    //
    return EFI_UNSUPPORTED;
  }

  if (EFI_ERROR (UkeFdtCell (Fdt, Node, "reg", NameIndex * 2, &Low)) ||
      EFI_ERROR (UkeFdtCell (Fdt, Node, "reg", (NameIndex * 2) + 1, &High)))
  {
    return EFI_NOT_FOUND;
  }

  *Address = Low;
  *Size    = High;
  return EFI_SUCCESS;
}

//
// SPMI transport
//

STATIC
EFI_STATUS
UkeSpmiFindApid (
  IN  UKE_SPMI_ARB  *Arb,
  IN  UINT8         Sid,
  IN  UINT16        Address,
  OUT UINT32        *Apid
  )
{
  UINT32  Index;
  UINT32  Offset;
  UINT32  Entry;
  UINT32  Ppid;

  Ppid = ((UINT32)Sid << 8) | ((UINT32)Address >> 8);

  for (Index = Arb->BaseApid; Index < (Arb->BaseApid + Arb->ApidCount); Index++) {
    Offset = Arb->MapOffset + 4 * Index;
    if ((Offset + sizeof (UINT32)) > Arb->CoreSize) {
      break;
    }

    Entry = MmioRead32 (Arb->CoreBase + Offset);
    if (Entry == 0) {
      continue;
    }

    if (((Entry >> 8) & UKE_ARB_PPID_MASK) == Ppid) {
      *Apid = Index;
      return EFI_SUCCESS;
    }
  }

  return EFI_NOT_FOUND;
}

STATIC
EFI_STATUS
UkeSpmiReadByte (
  IN  UKE_SPMI_ARB  *Arb,
  IN  UINT8         Sid,
  IN  UINT16        Address,
  OUT UINT8         *Data
  )
{
  EFI_STATUS  Status;
  UINT32      Apid;
  UINT32      Offset;
  UINT32      Cmd;
  UINT32      Sts;
  UINT64      Frequency;
  UINT64      TimeoutTicks;
  UINT64      Start;

  Status = UkeSpmiFindApid (Arb, Sid, Address, &Apid);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Arb->Version >= UKE_ARB_VERSION_V7_MIN) {
    Offset = UKE_ARB_OBS_EE_V7 * Arb->Ee + UKE_ARB_OBS_STRIDE_V7 * Apid;
  } else {
    Offset = UKE_ARB_OBS_EE_V5 * Arb->Ee + UKE_ARB_OBS_STRIDE_V5 * Apid;
  }

  if ((Offset + UKE_ARB_REG_RDATA0 + sizeof (UINT32)) > Arb->ObsSize) {
    return EFI_DEVICE_ERROR;
  }

  Cmd = ((UINT32)UKE_ARB_OP_READ << 27) | (((UINT32)Address & 0xFF) << 4);

  MmioWrite32 (Arb->ObsBase + Offset + UKE_ARB_REG_CMD, Cmd);
  MemoryFence ();

  Frequency    = GetPerformanceCounterProperties (NULL, NULL);
  TimeoutTicks = MultU64x32 (Frequency, UKE_ARB_TIMEOUT_US) / 1000000;
  if (TimeoutTicks == 0) {
    TimeoutTicks = 1;
  }

  Start = GetPerformanceCounter ();
  for ( ; ;) {
    Sts = MmioRead32 (Arb->ObsBase + Offset + UKE_ARB_REG_STATUS);
    if ((Sts & UKE_ARB_STS_DONE) != 0) {
      break;
    }

    if ((GetPerformanceCounter () - Start) >= TimeoutTicks) {
      return EFI_TIMEOUT;
    }

    CpuPause ();
  }

  if ((Sts & (UKE_ARB_STS_FAILURE | UKE_ARB_STS_DENIED | UKE_ARB_STS_DROPPED)) != 0) {
    return EFI_DEVICE_ERROR;
  }

  *Data = (UINT8)(MmioRead32 (Arb->ObsBase + Offset + UKE_ARB_REG_RDATA0) & 0xFF);
  return EFI_SUCCESS;
}

/**
  The execution environment this EE may write to, for one SPMI peripheral.

  Linux reads this before every write (pmic_arb_offset_v7(), [LX]
  spmi-pmic-arb.c:1416-1421): the APID ownership table in "cnfg" holds the writing
  EE per APID, and if it is not us the arbiter refuses the transaction.  Checking it
  first turns "write silently does nothing" into one log line that names the owner.
**/
STATIC
EFI_STATUS
UkeSpmiApidOwner (
  IN  UKE_SPMI_ARB  *Arb,
  IN  UINT8         Sid,
  IN  UINT16        Address,
  OUT UINT32        *Owner
  )
{
  UINT32  Apid;
  UINT32  Offset;
  EFI_STATUS  Status;

  if ((Arb->CnfgBase == 0) || (Arb->CnfgSize == 0)) {
    return EFI_UNSUPPORTED;
  }

  Status = UkeSpmiFindApid (Arb, Sid, Address, &Apid);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  //
  // v2 and later: cnfg + 0x700 + 4*apid [LX] :1562-1564.  v7 spaces the table per bus
  // and indexes it from base_apid (:1570-1576); on this board base_apid is 0 for
  // bus 0, and the bound below keeps a bad base from reading outside the window.
  //
  if ((Apid >= UKE_ARB_APID_BASE_MAX) || (Apid < Arb->BaseApid)) {
    return EFI_UNSUPPORTED;
  }

  Offset = ((Arb->Version >= UKE_ARB_VERSION_V7_MIN) ?
            UKE_ARB_OWNER_STRIDE * (Apid - Arb->BaseApid) :
            UKE_ARB_OWNER_OFF_V2 + UKE_ARB_OWNER_STRIDE * Apid);

  if ((Offset + sizeof (UINT32)) > Arb->CnfgSize) {
    return EFI_DEVICE_ERROR;
  }

  *Owner = MmioRead32 (Arb->CnfgBase + Offset) & UKE_ARB_OWNER_MASK;
  return EFI_SUCCESS;
}

/**
  One single-byte SPMI write on the read/write channel.

  Same command word as the read (pmic_arb_fmt_cmd_v2(), [LX] spmi-pmic-arb.c:1432-1435)
  with PMIC_ARB_OP_WRITE = 14 (:85); the byte goes to PMIC_ARB_WDATA0 (:39) before the
  command, and the channel offset is 0x1000*apid in "chnls" on v7 (:1420), not the
  observer window the read uses.  Bounded by the same 1000 us budget as the read
  (:104); FAILURE, DENIED and DROPPED are errors (:62-67).
**/
STATIC
EFI_STATUS
UkeSpmiWriteByte (
  IN UKE_SPMI_ARB  *Arb,
  IN UINT8         Sid,
  IN UINT16        Address,
  IN UINT8         Data
  )
{
  EFI_STATUS  Status;
  UINT32      Apid;
  UINT32      Offset;
  UINT32      Cmd;
  UINT32      Sts;
  UINT32      Owner;
  UINT64      Frequency;
  UINT64      TimeoutTicks;
  UINT64      Start;

  Status = UkeSpmiFindApid (Arb, Sid, Address, &Apid);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if ((Arb->ChnlsBase == 0) || (Arb->ChnlsSize == 0)) {
    return EFI_UNSUPPORTED;
  }

  Status = UkeSpmiApidOwner (Arb, Sid, Address, &Owner);
  if (EFI_ERROR (Status)) {
    return Status;
  }

  if (Owner != Arb->Ee) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: SPMI write to sid %u addr 0x%x would be refused: apid %u is owned by ee %u, we are ee %u\n",
      Sid,
      Address,
      Apid,
      Owner,
      Arb->Ee
      ));
    return EFI_ACCESS_DENIED;
  }

  if (Arb->Version >= UKE_ARB_VERSION_V7_MIN) {
    Offset = UKE_ARB_RW_STRIDE_V7 * Apid;
  } else {
    if ((UINT64)UKE_ARB_RW_STRIDE_V5 * Apid > UKE_ARB_RW_STRIDE_MAX) {
      return EFI_DEVICE_ERROR;
    }

    Offset = UKE_ARB_RW_STRIDE_V5 * Apid;
  }

  if ((Offset + UKE_ARB_REG_RDATA0 + sizeof (UINT32)) > Arb->ChnlsSize) {
    return EFI_DEVICE_ERROR;
  }

  Cmd = ((UINT32)UKE_ARB_OP_WRITE << 27) | (((UINT32)Address & 0xFF) << 4);

  MmioWrite32 (Arb->ChnlsBase + Offset + UKE_ARB_REG_WDATA0, Data);
  MemoryFence ();
  MmioWrite32 (Arb->ChnlsBase + Offset + UKE_ARB_REG_CMD, Cmd);
  MemoryFence ();

  Frequency    = GetPerformanceCounterProperties (NULL, NULL);
  TimeoutTicks = MultU64x32 (Frequency, UKE_ARB_TIMEOUT_US) / 1000000;
  if (TimeoutTicks == 0) {
    TimeoutTicks = 1;
  }

  Start = GetPerformanceCounter ();
  for ( ; ;) {
    Sts = MmioRead32 (Arb->ChnlsBase + Offset + UKE_ARB_REG_STATUS);
    if ((Sts & UKE_ARB_STS_DONE) != 0) {
      break;
    }

    if ((GetPerformanceCounter () - Start) >= TimeoutTicks) {
      return EFI_TIMEOUT;
    }

    CpuPause ();
  }

  if ((Sts & (UKE_ARB_STS_FAILURE | UKE_ARB_STS_DENIED | UKE_ARB_STS_DROPPED)) != 0) {
    return EFI_DEVICE_ERROR;
  }

  return EFI_SUCCESS;
}

//
// Key table
//

STATIC
UINT16
UkeLinuxCodeToScanCode (
  IN UINT32  LinuxCode
  )
{
  switch (LinuxCode) {
    case UKE_LINUX_KEY_POWER:
      return SCAN_SUSPEND;
    case UKE_LINUX_KEY_VOLUMEUP:
      return SCAN_UP;
    case UKE_LINUX_KEY_VOLUMEDOWN:
      return SCAN_DOWN;
    default:
      return 0;
  }
}

STATIC
VOID
UkeAddKey (
  IN UINTN        ArbIndex,
  IN UINT8        Sid,
  IN UINT16       Address,
  IN UINT8        Bit,
  IN BOOLEAN      ActiveLow,
  IN UINT32       LinuxCode,
  IN CONST CHAR8  *Kind
  )
{
  UINTN   Index;
  UINT16  ScanCode;

  if ((mKeyCount >= UKE_PMIC_KEY_MAX) || (Address == 0)) {
    return;
  }

  ScanCode = UkeLinuxCodeToScanCode (LinuxCode);
  if (ScanCode == 0) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: %a key with linux,code %u has no menu meaning; ignored\n",
      Kind,
      LinuxCode
      ));
    return;
  }

  for (Index = 0; Index < mKeyCount; Index++) {
    if ((mKey[Index].Sid == Sid) && (mKey[Index].Address == Address) &&
        (mKey[Index].Bit == Bit))
    {
      return;
    }
  }

  mKey[mKeyCount].Used        = TRUE;
  mKey[mKeyCount].ArbIndex    = ArbIndex;
  mKey[mKeyCount].Sid         = Sid;
  mKey[mKeyCount].Address     = Address;
  mKey[mKeyCount].Bit         = Bit;
  mKey[mKeyCount].ActiveLow   = ActiveLow;
  mKey[mKeyCount].ScanCode    = ScanCode;
  mKey[mKeyCount].LinuxCode   = LinuxCode;
  mKey[mKeyCount].Kind        = Kind;
  mKey[mKeyCount].LastPressed = FALSE;
  mKeyCount++;

  DEBUG ((
    DEBUG_WARN,
    "UkeButtonsDxe: key %a linux,code %u -> scan 0x%x, sid %u, reg 0x%x, bit %u, active %a\n",
    Kind,
    LinuxCode,
    ScanCode,
    Sid,
    Address,
    Bit,
    ActiveLow ? "low" : "high"
    ));
}

/**
  TRUE for the PON subtypes Linux documents [LX] pm8941-pwrkey.c:25-31:
  PON_SUBTYPE_PRIMARY 1, SECONDARY 2, 1REG 3, GEN2_PRIMARY 4, GEN2_SECONDARY 5,
  GEN3_PBS 8, GEN3_HLOS 9.
**/
STATIC
BOOLEAN
UkePonSubtypeKnown (
  IN UINT8  Subtype
  )
{
  switch (Subtype) {
    case 1:
    case 2:
    case 3:
    case 4:
    case 5:
    case 8:
    case 9:
      return TRUE;
    default:
      return FALSE;
  }
}

/**
  PON (power + volume down) keys of one PMIC.

  The PON base comes from the tree ("pon_hlos@1300" -> reg cell 0) and the
  compatible string picks the status bit exactly as Linux's of_device_id table does:
    "qcom,pmk8350-pwrkey" -> PON_GEN3_KPDPWR_N_SET  [LX] pm8941-pwrkey.c:437-443
    "qcom,pmk8350-resin"  -> PON_GEN3_RESIN_N_SET   [LX] pm8941-pwrkey.c:445-451
    "qcom,pm8941-pwrkey"  -> PON_KPDPWR_N_SET       [LX] pm8941-pwrkey.c:419-426
    "qcom,pm8941-resin"   -> PON_RESIN_N_SET        [LX] pm8941-pwrkey.c:428-435
  Driving that table into the probe is pm8941_pwr_key_id_table [LX] :454-462.
  A set bit means pressed: pm8941_pwrkey_irq() masks RT_STS with the status bit and
  reports the result to input_report_key(), and only a cleared bit counts as a
  release [LX] pm8941-pwrkey.c:163-186.
**/
STATIC
VOID
UkeCollectPonKeys (
  IN CONST VOID  *Fdt,
  IN UINTN       ArbIndex,
  IN INT32       PmicNode,
  IN UINT8       Sid
  )
{
  UKE_SPMI_ARB  *Arb;
  INT32         Pon;
  INT32         Child;
  UINT32        PonBase;
  UINT32        LinuxCode;
  UINT8         Subtype;
  UINT8         Bit;
  EFI_STATUS    Status;

  Arb = &mArb[ArbIndex];

  Pon = UkeFdtFindCompatible (Fdt, PmicNode, "qcom,pm8998-pon");
  if (Pon < 0) {
    return;
  }

  if (EFI_ERROR (UkeFdtCell (Fdt, Pon, "reg", 0, &PonBase))) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: PON node on sid %u has no reg\n", Sid));
    return;
  }

  //
  // Prove the address before trusting it: PON_REV2/PON_SUBTYPE sit at 0x01/0x05 of
  // the peripheral [LX] pm8941-pwrkey.c:21-31, and a peripheral that does not
  // answer with one of the documented subtypes is not the PON.
  //
  Status = UkeSpmiReadByte (Arb, Sid, (UINT16)(PonBase + UKE_PON_REG_SUBTYPE), &Subtype);
  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: PON at sid %u base 0x%x unreadable (%r); PON keys dropped\n",
      Sid,
      PonBase,
      Status
      ));
    return;
  }

  if (!UkePonSubtypeKnown (Subtype)) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: peripheral at sid %u base 0x%x has subtype 0x%x, not a PON; dropped\n",
      Sid,
      PonBase,
      Subtype
      ));
    return;
  }

  DEBUG ((
    DEBUG_WARN,
    "UkeButtonsDxe: PON sid %u base 0x%x subtype 0x%x\n",
    Sid,
    PonBase,
    Subtype
    ));

  //
  // Remember the peripheral so the startup sweep can print its RT_STS next to the
  // PMIC GPIO table: the PON keys are the two that work, so they are the control.
  //
  if (mPonCount < UKE_PON_MAX) {
    mPon[mPonCount].Used        = TRUE;
    mPon[mPonCount].ArbIndex    = ArbIndex;
    mPon[mPonCount].Sid         = Sid;
    mPon[mPonCount].Base        = PonBase;
    mPon[mPonCount].Subtype     = Subtype;
    mPon[mPonCount].RtSts       = 0;
    mPon[mPonCount].RtStsValid  = FALSE;
    mPonCount++;
  }

  for (Child = FdtFirstSubnode (Fdt, Pon); Child >= 0; Child = FdtNextSubnode (Fdt, Child)) {
    Bit = 0;

    if (UkeFdtHasCompatible (Fdt, Child, "qcom,pmk8350-pwrkey")) {
      Bit = UKE_PON_BIT_GEN3_KPDPWR;
    } else if (UkeFdtHasCompatible (Fdt, Child, "qcom,pmk8350-resin")) {
      Bit = UKE_PON_BIT_GEN3_RESIN;
    } else if (UkeFdtHasCompatible (Fdt, Child, "qcom,pm8941-pwrkey")) {
      Bit = UKE_PON_BIT_KPDPWR;
    } else if (UkeFdtHasCompatible (Fdt, Child, "qcom,pm8941-resin")) {
      Bit = UKE_PON_BIT_RESIN;
    } else {
      //
      // Everything else includes the bark variants, which Linux matches with their
      // own compatibles and which this driver does not report: a bark is a
      // shutdown warning, not a menu key.
      //
      continue;
    }

    if (EFI_ERROR (UkeFdtCell (Fdt, Child, "linux,code", 0, &LinuxCode))) {
      continue;
    }

    UkeAddKey (
      ArbIndex,
      Sid,
      (UINT16)(PonBase + UKE_PON_REG_RT_STS),
      Bit,
      FALSE,
      LinuxCode,
      "pon"
      );
  }
}

/**
  TRUE when a pinctrl state's space-separated "pins" list names pad number PinCell,
  i.e. "gpio6" for the cell the key's "gpios" carries.  Both numbers are the tree's
  1-based pad numbers, which is why they are compared before any subtraction.
**/
STATIC
BOOLEAN
UkePinsNamePad (
  IN CONST CHAR8  *Pins,
  IN INT32        Length,
  IN UINT32       PinCell
  )
{
  UINTN    Offset;
  UINTN    Start;
  UINTN    End;
  UINTN    Index;
  UINT32   Value;
  BOOLEAN  HaveDigits;

  Offset = 0;
  while (Offset < (UINTN)Length) {
    while (((UINTN)Length > Offset) && (Pins[Offset] == ' ')) {
      Offset++;
    }

    Start = Offset;
    while (((UINTN)Length > Offset) && (Pins[Offset] != ' ') && (Pins[Offset] != 0)) {
      Offset++;
    }

    End = Offset;
    if (((End - Start) > 4) && (AsciiStrnCmp (Pins + Start, "gpio", 4) == 0)) {
      Value      = 0;
      HaveDigits = FALSE;
      for (Index = Start + 4; Index < End; Index++) {
        if ((Pins[Index] < '0') || (Pins[Index] > '9')) {
          HaveDigits = FALSE;
          break;
        }

        Value      = Value * 10 + (UINT32)(Pins[Index] - '0');
        HaveDigits = TRUE;
      }

      if (HaveDigits && (Value == PinCell)) {
        return TRUE;
      }
    }

    if ((End == Start) && (Offset >= (UINTN)Length)) {
      break;
    }
  }

  return FALSE;
}

/**
  The pinctrl state the gpio-keys node applies to this pad.

  gpio-keys carries "pinctrl-0 = <&key_vol_up_default>" and that state is what Linux
  feeds to pinconf: input-enable, bias-pull-up, power-source in this tree.  Reading
  them here means the pads this driver configures are configured the way the tree asks,
  not the way this file guesses.
**/
STATIC
VOID
UkeFdtPadState (
  IN  CONST VOID     *Fdt,
  IN  INT32          Root,
  IN  INT32          KeysNode,
  IN  UINT32         PinCell,
  OUT UKE_PAD_STATE  *State
  )
{
  CONST CHAR8  *Pins;
  CONST CHAR8  *Func;
  INT32        PinsLength;
  INT32        FuncLength;
  UINTN        Count;
  UINTN        Index;
  UINT32       Phandle;
  UINT32       Value;
  INT32        Node;

  ZeroMem (State, sizeof (*State));

  Count = UkeFdtCellCount (Fdt, KeysNode, "pinctrl-0");
  for (Index = 0; Index < Count; Index++) {
    if (EFI_ERROR (UkeFdtCell (Fdt, KeysNode, "pinctrl-0", Index, &Phandle))) {
      continue;
    }

    Node = UkeFdtPhandle (Fdt, Root, Phandle);
    if (Node < 0) {
      continue;
    }

    Pins = FdtGetProp (Fdt, Node, "pins", &PinsLength);
    if ((Pins == NULL) || (PinsLength <= 0) || !UkePinsNamePad (Pins, PinsLength, PinCell)) {
      continue;
    }

    State->Found       = TRUE;
    State->InputEnable = UkeFdtHasProp (Fdt, Node, "input-enable");
    State->PullUp      = UkeFdtHasProp (Fdt, Node, "bias-pull-up");
    State->HighZ       = UkeFdtHasProp (Fdt, Node, "bias-high-impedance");
    State->NormalFunc  = TRUE;

    FuncLength = 0;
    Func       = FdtGetProp (Fdt, Node, "function", &FuncLength);
    if ((Func != NULL) && (FuncLength > 0)) {
      State->NormalFunc = (BOOLEAN)(AsciiStrCmp (Func, "normal") == 0);
    }

    if (!EFI_ERROR (UkeFdtCell (Fdt, Node, "power-source", 0, &Value))) {
      State->PowerSourceValid = TRUE;
      State->PowerSource      = Value & 0x7;
    }

    return;
  }
}

/**
  Linux's subtype names [LX] pinctrl-spmi-gpio.c:36-43, and the number of VIN sources
  each one has (:826-861).  0x12 - what this board's key pad reports - is an LV pad
  with two sources, i.e. pad->lv_mv_type is true for it.
**/
STATIC
CONST CHAR8 *
UkeGpioSubtypeName (
  IN UINT8  Subtype
  )
{
  switch (Subtype) {
    case 0x01:
      return "GPIO_4CH";
    case 0x05:
      return "GPIOC_4CH";
    case 0x09:
      return "GPIO_8CH";
    case 0x0D:
      return "GPIOC_8CH";
    case 0x10:
      return "GPIO_LV";
    case 0x11:
      return "GPIO_MV";
    case 0x12:
      return "GPIO_LV_VIN2";
    case 0x13:
      return "GPIO_MV_VIN3";
    default:
      return "unknown";
  }
}

STATIC
UINT32
UkeGpioNumSources (
  IN UINT8  Subtype
  )
{
  switch (Subtype) {
    case 0x01:
    case 0x05:
      return 4;
    case 0x09:
    case 0x0D:
      return 8;
    case 0x10:
      return 1;
    case 0x11:
    case 0x12:
      return 2;
    case 0x13:
      return 3;
    default:
      return 0;
  }
}

STATIC
BOOLEAN
UkeGpioIsLvMv (
  IN UINT8  Subtype
  )
{
  return (BOOLEAN)((Subtype >= UKE_GPIO_SUBTYPE_LV_MIN) && (Subtype <= UKE_GPIO_SUBTYPE_LV_MAX));
}

STATIC
UINT32
UkeGpioPadDir (
  IN BOOLEAN  LvMv,
  IN UINT8    Mode
  )
{
  if (LvMv) {
    return (UINT32)(Mode & UKE_GPIO_LV_MV_DIR_MASK);
  }

  return (UINT32)((Mode >> UKE_GPIO_MODE_DIR_SHIFT) & UKE_GPIO_MODE_DIR_MASK);
}

/**
  One conditional register write on the key pad, with the read-back that makes the
  next log decisive: whatever is written is read again before anything trusts it.
**/
STATIC
BOOLEAN
UkeGpioWriteStep (
  IN UKE_GPIO_CTRL_SLOT  *Ctrl,
  IN UINT32              Pad,
  IN UINT8               Reg,
  IN UINT8               Have,
  IN UINT8               Want
  )
{
  EFI_STATUS  Status;
  UINT16      Address;
  UINT8       ReadBack;

  Address = (UINT16)(Ctrl->Base + UKE_GPIO_ADDR_RANGE * Pad + Reg);

  Status = UkeSpmiWriteByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid, Address, Want);
  if (EFI_ERROR (Status)) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: gpio pad %u reg 0x%x: write 0x%x failed (%r); pad left partially configured\n",
      Pad,
      Address,
      Want,
      Status
      ));
    return FALSE;
  }

  ReadBack = 0;
  if (EFI_ERROR (UkeSpmiReadByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid, Address, &ReadBack))) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: gpio pad %u reg 0x%x: written but not readable back\n",
      Pad,
      Address
      ));
    return FALSE;
  }

  DEBUG ((
    DEBUG_WARN,
    "UkeButtonsDxe: gpio pad %u reg 0x%x: 0x%x -> 0x%x, read back 0x%x%s\n",
    Pad,
    Address,
    Have,
    Want,
    ReadBack,
    (ReadBack == Want) ? "" : " (MISMATCH)"
    ));

  return (BOOLEAN)(ReadBack == Want);
}

/**
  Make one PMIC GPIO pad usable as a digital input, the way Linux does it, and then
  read it back.

  Why this exists at all: the first round only read RT_STS, on the theory that the pad
  arrived already configured.  Hardware says otherwise - pin 6 of PMXR2230 answers
  every read with 0x0, which is what a pad whose block is not enabled reports.  Linux
  reads a pad level only after it has verified the pad is an enabled digital input
  ([LX] pinctrl-spmi-gpio.c:752-762), and its configuration write is this list, in this
  order (:576-650):
      DIG_VIN_CTL  = power-source            (:576-578)
      DIG_PULL_CTL = pull strength           (:582-584)
      DIG_IN_CTL   = 0 (no DTEST diversion)  (:596-606)
      MODE_CTL     = digital input           (:619-627 for LV/MV, :655-661 otherwise)
      EN_CTL       = is_enabled << 7         (:648-650)
  Only the steps whose current value is wrong are performed, so a pad the bootloader
  already configured correctly is not touched at all.

  Refused, with a log line, when the pad is in a state this list does not describe:
  driven as an output, in analog pass-through, biased high-impedance by the tree, asked
  for a non-normal function, pulled down although the key needs a pull-up, or sitting
  on an APID another execution environment owns.
**/
STATIC
BOOLEAN
UkeGpioPadEnableInput (
  IN UKE_GPIO_CTRL_SLOT  *Ctrl,
  IN UINT32              Pad,
  IN BOOLEAN             ActiveLow
  )
{
  UKE_PAD_STATE  *State;
  UKE_SPMI_ARB   *Arb;
  UINT32         PadBase;
  UINT32         Dir;
  UINT32         Sources;
  UINT8          RtSts;
  UINT8          EnCtl;
  UINT8          Mode;
  UINT8          Pull;
  UINT8          Vin;
  UINT8          DigIn;
  UINT8          WantVin;
  UINT8          WantPull;
  UINT8          WantMode;
  UINT8          WantEn;
  BOOLEAN        LvMv;
  BOOLEAN        WantPullUp;

  State   = &Ctrl->PadState;
  Arb     = &mArb[Ctrl->ArbIndex];
  PadBase = Ctrl->Base + UKE_GPIO_ADDR_RANGE * Pad;
  LvMv    = UkeGpioIsLvMv (Ctrl->Subtype);

  RtSts = 0;
  EnCtl = 0;
  Mode  = 0;
  Pull  = 0;
  Vin   = 0;
  DigIn = 0;
  if (EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_RT_STS), &RtSts)) ||
      EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_EN_CTL), &EnCtl)) ||
      EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_MODE_CTL), &Mode)) ||
      EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_DIG_PULL), &Pull)) ||
      EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_DIG_VIN), &Vin)) ||
      EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_DIG_IN), &DigIn)))
  {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: gpio pad %u is unreadable; left untouched\\n",
      Pad
      ));
    return FALSE;
  }

  //
  // Raw values first, before any of them is interpreted or acted on.
  //
  DEBUG ((
    DEBUG_WARN,
    "UkeButtonsDxe: gpio pad %u (%a) before: rt_sts 0x%x en_ctl 0x%x mode 0x%x pull 0x%x vin 0x%x "
    "dig_in 0x%x; tree asks input %a, pull-up %a, power-source %a\n",
    Pad,
    UkeGpioSubtypeName (Ctrl->Subtype),
    (UINT32)RtSts,
    (UINT32)EnCtl,
    (UINT32)Mode,
    (UINT32)Pull,
    (UINT32)Vin,
    (UINT32)DigIn,
    State->InputEnable ? "yes" : "no",
    State->PullUp ? "yes" : "no",
    State->PowerSourceValid ? "set" : "absent"
    ));

  Dir = UkeGpioPadDir (LvMv, Mode);
  if (Dir != UKE_GPIO_MODE_DIGITAL_IN) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: gpio pad %u is in mode %u (%a), not a digital input; left untouched\\n",
      Pad,
      Dir,
      (Dir == UKE_GPIO_MODE_DIGITAL_OUT) ? "digital output" :
      ((Dir == UKE_GPIO_MODE_DIGITAL_IO) ? "input+output" : "analog pass-through")
      ));
    return FALSE;
  }

  if (State->HighZ) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: gpio pad %u is bias-high-impedance in the device tree; left untouched\\n",
      Pad
      ));
    return FALSE;
  }

  if (State->Found && !State->NormalFunc) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: gpio pad %u asks for a non-normal function in the device tree; left untouched\\n",
      Pad
      ));
    return FALSE;
  }

  if (!State->Found) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: no pinctrl state names pad %u; assuming input-enable and, for an active-low key, bias-pull-up\\n",
      Pad
      ));
  }

  //
  // A pad that is off reads 0 for ever; a pad that is on but floating reads whatever
  // it likes.  GPIO_ACTIVE_LOW means the line idles high and the key pulls it to
  // ground, so it needs the pull-up the tree asks for (live.dts: "bias-pull-up").
  //
  WantPullUp = (BOOLEAN)(State->PullUp || (!State->Found && ActiveLow));
  WantPull   = (UINT8)(WantPullUp ? UKE_GPIO_PULL_UP_30 : Pull);

  if (WantPullUp && (Pull == UKE_GPIO_PULL_DOWN)) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: gpio pad %u is pulled down but the key needs a pull-up; left untouched\\n",
      Pad
      ));
    return FALSE;
  }

  WantVin = Vin;
  if (State->PowerSourceValid) {
    Sources = UkeGpioNumSources (Ctrl->Subtype);
    if ((Sources != 0) && (State->PowerSource < Sources)) {
      WantVin = (UINT8)State->PowerSource;
    } else {
      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: gpio pad %u power-source %u is outside the %u sources of subtype 0x%x; left as 0x%x\\n",
        Pad,
        State->PowerSource,
        Sources,
        Ctrl->Subtype,
        Vin
        ));
    }
  }

  WantMode = UKE_GPIO_MODE_DIGITAL_IN;
  WantEn   = UKE_GPIO_EN_MASTER;

  if (Vin != WantVin) {
    if (!UkeGpioWriteStep (Ctrl, Pad, UKE_GPIO_REG_DIG_VIN, Vin, WantVin)) {
      return FALSE;
    }
  }

  if (Pull != WantPull) {
    if (!UkeGpioWriteStep (Ctrl, Pad, UKE_GPIO_REG_DIG_PULL, Pull, WantPull)) {
      return FALSE;
    }
  }

  if ((DigIn & UKE_GPIO_LV_MV_DTEST_IN) != 0) {
    if (!UkeGpioWriteStep (Ctrl, Pad, UKE_GPIO_REG_DIG_IN, DigIn, 0)) {
      return FALSE;
    }
  }

  if (Mode != WantMode) {
    if (!UkeGpioWriteStep (Ctrl, Pad, UKE_GPIO_REG_MODE_CTL, Mode, WantMode)) {
      return FALSE;
    }
  }

  if ((EnCtl & UKE_GPIO_EN_MASTER) == 0) {
    if (!UkeGpioWriteStep (Ctrl, Pad, UKE_GPIO_REG_EN_CTL, EnCtl, WantEn)) {
      return FALSE;
    }
  }

  //
  // Read back again, so the log says whether the pad now reports a level at all.
  //
  RtSts = 0;
  EnCtl = 0;
  Mode  = 0;
  Pull  = 0;
  if (EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_RT_STS), &RtSts)) ||
      EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_EN_CTL), &EnCtl)) ||
      EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_MODE_CTL), &Mode)) ||
      EFI_ERROR (UkeSpmiReadByte (Arb, Ctrl->Sid, (UINT16)(PadBase + UKE_GPIO_REG_DIG_PULL), &Pull)))
  {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: gpio pad %u cannot be read back after configuration\\n", Pad));
    return FALSE;
  }

  DEBUG ((
    DEBUG_WARN,
    "UkeButtonsDxe: gpio pad %u (%a) after: rt_sts 0x%x en_ctl 0x%x mode 0x%x pull 0x%x; "
    "a released active-%a key should read %a\\n",
    Pad,
    UkeGpioSubtypeName (Ctrl->Subtype),
    (UINT32)RtSts,
    (UINT32)EnCtl,
    (UINT32)Mode,
    (UINT32)Pull,
    ActiveLow ? "low" : "high",
    ActiveLow ? "1" : "0"
    ));

  return (BOOLEAN)(((EnCtl & UKE_GPIO_EN_MASTER) != 0) &&
                   (UkeGpioPadDir (LvMv, Mode) == UKE_GPIO_MODE_DIGITAL_IN));
}

/**
  Every gpio-keys entry that points at a reachable PMIC GPIO.

  The tree carries /gpio_key/vol_up with "gpios = <&pmxr2230_gpios 6 GPIO_ACTIVE_LOW>",
  so the work is: resolve the phandle to the controller node, find which PMIC (and so
  which slave id) contains that controller, then turn the pad number into a register
  address the way Linux does:

      pad->base = <controller reg cell 0> + pad * PMIC_GPIO_ADDRESS_RANGE
      pad       = <gpios cell 0> - PMIC_GPIO_PHYSICAL_OFFSET

  The second line is the part that has to be spelled out: the device tree numbers pads
  from 1 ("gpio6"), the register blocks from 0, and Linux subtracts the difference in
  of_xlate [LX] pinctrl-spmi-gpio.c:786 (offset :112) before indexing pads[] (:1117 with
  the range at :28).  The pressed level is bit 0 of that pad's RT_STS [LX] :45-46, read
  at :756-760.
**/
STATIC
VOID
UkeCollectGpioKeys (
  IN CONST VOID  *Fdt,
  IN INT32       Root
  )
{
  INT32       KeysNode;
  INT32       Child;
  INT32       Controller;
  UINT32      Phandle;
  UINT32      PinCell;
  UINT32      Pad;
  UINT32      Flags;
  UINT32      GpioBase;
  UINT32      Address;
  UINT32      LinuxCode;
  UINTN       Cells;
  UINTN       Slot;
  UINTN       Pmic;
  UINT8       Type;
  UINT8       Subtype;
  EFI_STATUS  Status;

  KeysNode = UkeFdtFindCompatible (Fdt, Root, "gpio-keys");
  if (KeysNode < 0) {
    return;
  }

  for (Child = FdtFirstSubnode (Fdt, KeysNode); Child >= 0; Child = FdtNextSubnode (Fdt, Child)) {
    //
    // "gpios" is <phandle pin flags> for a two-cell GPIO controller, which is what
    // every PMIC GPIO controller in this tree declares ("#gpio-cells = <0x02>").
    //
    Cells = UkeFdtCellCount (Fdt, Child, "gpios");
    if (Cells != 3) {
      continue;
    }

    if (EFI_ERROR (UkeFdtCell (Fdt, Child, "gpios", 0, &Phandle)) ||
        EFI_ERROR (UkeFdtCell (Fdt, Child, "gpios", 1, &PinCell)) ||
        EFI_ERROR (UkeFdtCell (Fdt, Child, "gpios", 2, &Flags)))
    {
      continue;
    }

    if (EFI_ERROR (UkeFdtCell (Fdt, Child, "linux,code", 0, &LinuxCode))) {
      continue;
    }

    if ((PinCell < UKE_GPIO_PHYSICAL_OFFSET) || (PinCell > UKE_GPIO_SWEEP_PINS)) {
      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: gpio key pad cell %u is outside 1..%u; dropped\n",
        PinCell,
        (UINT32)UKE_GPIO_SWEEP_PINS
        ));
      continue;
    }

    //
    // The one arithmetic step that is easy to get wrong: 1-based cell -> 0-based pad.
    //
    Pad = PinCell - UKE_GPIO_PHYSICAL_OFFSET;

    Controller = UkeFdtPhandle (Fdt, Root, Phandle);
    if (Controller < 0) {
      continue;
    }

    if (EFI_ERROR (UkeFdtCell (Fdt, Controller, "reg", 0, &GpioBase))) {
      continue;
    }

    for (Pmic = 0; Pmic < mPmicCount; Pmic++) {
      if (!UkeFdtContains (Fdt, mPmic[Pmic].Node, Controller)) {
        continue;
      }

      Address = GpioBase + UKE_GPIO_ADDR_RANGE * Pad + UKE_GPIO_REG_RT_STS;

      //
      // Resolved, before anything is derived from it: this line is the whole answer to
      // "what did the driver decide the key is".
      //
      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: gpio key: dt pad cell %u -> pad %u, ctrl sid %u base 0x%x, "
        "flags 0x%x (%a), reg 0x%x, linux,code %u\n",
        PinCell,
        Pad,
        mPmic[Pmic].Sid,
        GpioBase,
        Flags,
        ((Flags & UKE_GPIO_ACTIVE_LOW) != 0) ? "active low" : "active high",
        Address,
        LinuxCode
        ));

      //
      // Same guard as for the PON, and at the pad's own block: Linux populates every
      // pad from its own TYPE/SUBTYPE [LX] pinctrl-spmi-gpio.c:813-869, so reading the
      // pad's block also proves that this SPMI peripheral exists before its RT_STS is
      // trusted.
      //
      Status = UkeSpmiReadByte (
                 &mArb[mPmic[Pmic].ArbIndex],
                 mPmic[Pmic].Sid,
                 (UINT16)(GpioBase + UKE_GPIO_ADDR_RANGE * Pad + UKE_GPIO_REG_TYPE),
                 &Type
                 );
      if (!EFI_ERROR (Status)) {
        Status = UkeSpmiReadByte (
                   &mArb[mPmic[Pmic].ArbIndex],
                   mPmic[Pmic].Sid,
                   (UINT16)(GpioBase + UKE_GPIO_ADDR_RANGE * Pad + UKE_GPIO_REG_SUBTYPE),
                   &Subtype
                   );
      }

      if (EFI_ERROR (Status)) {
        DEBUG ((
          DEBUG_WARN,
          "UkeButtonsDxe: gpio pad %u on sid %u at 0x%x unreadable (%r); gpio keys dropped\n",
          Pad,
          mPmic[Pmic].Sid,
          Address,
          Status
          ));
        break;
      }

      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: gpio pad %u (sid %u) type 0x%x subtype 0x%x\n",
        Pad,
        mPmic[Pmic].Sid,
        Type,
        Subtype
        ));

      if (Type != UKE_GPIO_TYPE_VALUE) {
        DEBUG ((
          DEBUG_WARN,
          "UkeButtonsDxe: gpio pad %u type 0x%x is not a PMIC GPIO; gpio keys dropped\n",
          Pad,
          Type
          ));
        break;
      }

      //
      // Remember the controller for the sweep, once per (sid, base).
      //
      for (Slot = 0; Slot < mGpioCtrlCount; Slot++) {
        if ((mGpioCtrl[Slot].Sid == mPmic[Pmic].Sid) && (mGpioCtrl[Slot].Base == GpioBase)) {
          break;
        }
      }

      if (Slot == mGpioCtrlCount) {
        if (mGpioCtrlCount >= UKE_GPIO_CTRL_MAX) {
          break;
        }

        ZeroMem (&mGpioCtrl[mGpioCtrlCount], sizeof (mGpioCtrl[0]));
        mGpioCtrl[mGpioCtrlCount].Used     = TRUE;
        mGpioCtrl[mGpioCtrlCount].ArbIndex = mPmic[Pmic].ArbIndex;
        mGpioCtrl[mGpioCtrlCount].Sid      = mPmic[Pmic].Sid;
        mGpioCtrl[mGpioCtrlCount].Base     = GpioBase;
        mGpioCtrlCount++;
      }

      mGpioCtrl[Slot].PinCell = PinCell;
      mGpioCtrl[Slot].Pad     = Pad;
      mGpioCtrl[Slot].Flags   = Flags;
      mGpioCtrl[Slot].Address = Address;
      mGpioCtrl[Slot].Type    = Type;
      mGpioCtrl[Slot].Subtype = Subtype;

      //
      // What the tree asks of this pad, then the minimum it takes for RT_STS to mean
      // the bond pad.  A refusal here is a log line, not a lost boot: the key stays in
      // the table and the sweep shows why it may not track.
      //
      UkeFdtPadState (Fdt, Root, KeysNode, PinCell, &mGpioCtrl[Slot].PadState);
      mGpioCtrl[Slot].InputReady = UkeGpioPadEnableInput (
                                     &mGpioCtrl[Slot],
                                     Pad,
                                     (BOOLEAN)((Flags & UKE_GPIO_ACTIVE_LOW) != 0)
                                     );

      UkeAddKey (
        mPmic[Pmic].ArbIndex,
        mPmic[Pmic].Sid,
        (UINT16)Address,
        (UINT8)UKE_GPIO_RT_STS_BIT,
        (BOOLEAN)((Flags & UKE_GPIO_ACTIVE_LOW) != 0),
        LinuxCode,
        "gpio"
        );
      break;
    }
  }
}

/**
  Describe one arbiter node and every PMIC behind it.  Returns TRUE when the
  arbiter is usable.
**/
STATIC
BOOLEAN
UkeSpmiSetupArbiter (
  IN  CONST VOID  *Fdt,
  IN  INT32       Node,
  OUT UINTN       *ArbIndex
  )
{
  UKE_SPMI_ARB  *Arb;
  UINT64        Core;
  UINT64        CoreSize;
  UINT64        Obs;
  UINT64        ObsSize;
  UINT64        Chnls;
  UINT64        ChnlsSize;
  UINT64        Cnfg;
  UINT64        CnfgSize;
  UINT32        Ee;
  UINT32        BusId;
  UINT32        Features;
  UINT32        Features1;
  UINT32        ApidsThatFit;
  INT32         Child;
  UINT8         Sid;
  UINT32        Value;

  if (mArbCount >= UKE_ARB_MAX) {
    return FALSE;
  }

  if (EFI_ERROR (UkeFdtRegNamed (Fdt, Node, "core", &Core, &CoreSize))) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: SPMI arbiter at 0x%x has no usable core window\n", Node));
    return FALSE;
  }

  if (EFI_ERROR (UkeFdtRegNamed (Fdt, Node, "obsrvr", &Obs, &ObsSize))) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: SPMI arbiter at 0x%x has no usable obsrvr window\n", Node));
    return FALSE;
  }

  //
  // "chnls" carries the read/write channels and "cnfg" the APID ownership table
  // [LX] spmi-pmic-arb.c:1131-1133, :1562-1576.  They are optional here: without them
  // the driver still reads keys, it just may not configure a pad, which is the state
  // the image was in before this round.
  //
  Chnls     = 0;
  ChnlsSize = 0;
  Cnfg      = 0;
  CnfgSize  = 0;
  if (!EFI_ERROR (UkeFdtRegNamed (Fdt, Node, "chnls", &Chnls, &ChnlsSize))) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: SPMI arbiter at 0x%x has no chnls window; pad configuration unavailable\n", Node));
  }

  //
  // "cnfg" only exists to read the APID ownership table; without it a write is refused
  // by UkeSpmiWriteByte() rather than guessed at.
  //
  (VOID)UkeFdtRegNamed (Fdt, Node, "cnfg", &Cnfg, &CnfgSize);

  Ee    = 0;
  BusId = 0;
  if (!EFI_ERROR (UkeFdtCell (Fdt, Node, "qcom,ee", 0, &Value))) {
    Ee = Value;
  }

  if (!EFI_ERROR (UkeFdtCell (Fdt, Node, "qcom,bus-id", 0, &Value))) {
    BusId = Value;
  }

  if ((BusId > 1) || (Ee > 7)) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: SPMI bus-id %u / ee %u out of range; bus ignored\n", BusId, Ee));
    return FALSE;
  }

  Arb         = &mArb[mArbCount];
  ZeroMem (Arb, sizeof (*Arb));
  Arb->CoreBase  = (UINTN)Core;
  Arb->CoreSize  = (UINT32)CoreSize;
  Arb->ObsBase   = (UINTN)Obs;
  Arb->ObsSize   = (UINT32)ObsSize;
  Arb->ChnlsBase = (UINTN)Chnls;
  Arb->ChnlsSize = (UINT32)ChnlsSize;
  Arb->CnfgBase  = (UINTN)Cnfg;
  Arb->CnfgSize  = (UINT32)CnfgSize;
  Arb->Ee        = Ee;

  //
  // Version, then the APID space of this bus [LX] spmi-pmic-arb.c:1815-1830 and
  // :1279-1297: bus 0 owns the first FEATURES APIDs, bus 1 the next FEATURES1.
  //
  Arb->Version = MmioRead32 (Arb->CoreBase + UKE_ARB_REG_VERSION);
  if (Arb->Version >= UKE_ARB_VERSION_V7_MIN) {
    Arb->MapOffset = UKE_ARB_MAP_OFFSET_V7;
  } else if (Arb->Version >= UKE_ARB_VERSION_V5_MIN) {
    Arb->MapOffset = UKE_ARB_MAP_OFFSET_V5;
  } else {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: SPMI arbiter version 0x%x is not v5/v7; keys unavailable\n",
      Arb->Version
      ));
    return FALSE;
  }

  Features  = MmioRead32 (Arb->CoreBase + UKE_ARB_REG_FEATURES) & UKE_ARB_FEATURES_MASK;
  Features1 = 0;
  if (Arb->Version >= UKE_ARB_VERSION_V7_MIN) {
    Features1 = MmioRead32 (Arb->CoreBase + UKE_ARB_REG_FEATURES1) & UKE_ARB_FEATURES_MASK;
  }

  if (BusId == 0) {
    Arb->BaseApid  = 0;
    Arb->ApidCount = Features;
  } else {
    Arb->BaseApid  = (Arb->Version >= UKE_ARB_VERSION_V7_MIN) ? Features : 0;
    Arb->ApidCount = (Arb->Version >= UKE_ARB_VERSION_V7_MIN) ? Features1 : Features;
  }

  if ((Arb->BaseApid + Arb->ApidCount) > UKE_ARB_APID_MAX) {
    Arb->ApidCount = (UKE_ARB_APID_MAX > Arb->BaseApid) ? UKE_ARB_APID_MAX - Arb->BaseApid : 0;
  }

  //
  // Never read past the end of the mapped "core" window.
  //
  // Never read past the end of the mapped "core" window: the APID map lives at
  // MapOffset + 4*apid inside it.
  //
  if (Arb->CoreSize > Arb->MapOffset) {
    ApidsThatFit = (Arb->CoreSize - Arb->MapOffset) / (UINT32)sizeof (UINT32);
    if (Arb->BaseApid >= ApidsThatFit) {
      Arb->ApidCount = 0;
    } else if ((Arb->BaseApid + Arb->ApidCount) > ApidsThatFit) {
      Arb->ApidCount = ApidsThatFit - Arb->BaseApid;
    }
  } else {
    Arb->ApidCount = 0;
  }

  DEBUG ((
    DEBUG_WARN,
    "UkeButtonsDxe: SPMI bus %u at core 0x%lx/0x%x obsrvr 0x%lx/0x%x chnls 0x%lx/0x%x "
    "cnfg 0x%lx: version 0x%x, ee %u, apid %u+%u\n",
    BusId,
    (UINT64)Arb->CoreBase,
    Arb->CoreSize,
    (UINT64)Arb->ObsBase,
    Arb->ObsSize,
    (UINT64)Arb->ChnlsBase,
    Arb->ChnlsSize,
    (UINT64)Arb->CnfgBase,
    Arb->Version,
    Arb->Ee,
    Arb->BaseApid,
    Arb->ApidCount
    ));

  if (Arb->ApidCount == 0) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: SPMI bus %u reports no APIDs; bus ignored\n", BusId));
    return FALSE;
  }

  *ArbIndex = mArbCount;
  mArbCount++;

  for (Child = FdtFirstSubnode (Fdt, Node); Child >= 0; Child = FdtNextSubnode (Fdt, Child)) {
    if (!UkeFdtHasCompatible (Fdt, Child, "qcom,spmi-pmic")) {
      continue;
    }

    if (EFI_ERROR (UkeFdtCell (Fdt, Child, "reg", 0, &Value))) {
      continue;
    }

    Sid = (UINT8)(Value & 0xF);
    if (mPmicCount < UKE_PMIC_MAX) {
      mPmic[mPmicCount].Node     = Child;
      mPmic[mPmicCount].Sid      = Sid;
      mPmic[mPmicCount].ArbIndex = *ArbIndex;
      mPmicCount++;
    }

    UkeCollectPonKeys (Fdt, *ArbIndex, Child, Sid);
  }

  return TRUE;
}

//
// One-shot diagnostic sweep
// -------------------------
// Everything below runs at most UKE_SWEEP_PHASE_MAX + 1 times and writes nothing.  It
// exists because "the key does not work" is not an answer a serial log can give: the
// resolved pad, the raw RT_STS of every pad of the controller, and the control
// registers that decide whether RT_STS is even connected to the bond pad all have to
// be in the same boot log.  Each register is read and *then* printed, before any
// polarity or enable logic looks at it.
//

STATIC
UINT64
UkeSecondsToTicks (
  IN UINT32  Seconds
  )
{
  UINT64  Ticks;

  if (mSweepPerSecond == 0) {
    return 0;
  }

  Ticks = MultU64x32 (mSweepPerSecond, Seconds);
  if (Ticks == 0) {
    Ticks = 1;
  }

  return Ticks;
}

/**
  Print every pad of one PMIC GPIO controller, raw.

  Per pad: RT_STS (the bit the key is read from), EN_CTL (bit 7 is the pad's master
  enable [LX] pinctrl-spmi-gpio.c:109-110, the same bit Linux writes at :372 and reads
  back at :677), MODE_CTL (bits [6:4] are the direction, 0 = digital input [LX] :62-65,
  decoded at :895-907), DIG_PULL_CTL (bits [2:0], Linux's pull decoding at :923-928) and
  DIG_VIN_CTL (power source).  A pad whose SPMI peripheral does not exist reads as
  "no RT_STS" and that is information too: it is where the block ends.

  When Delta is TRUE only the pads whose RT_STS differs from the init-time baseline are
  printed, so the log stays short and the line that appears is the answer.
**/
STATIC
VOID
UkePmicSweepGpio (
  IN UKE_GPIO_CTRL_SLOT  *Ctrl,
  IN BOOLEAN             Delta
  )
{
  UINT32      Pad;
  UINT32      PadBase;
  UINT32      Dir;
  UINT8       RtSts;
  UINT8       EnCtl;
  UINT8       Mode;
  UINT8       Pull;
  UINT8       Vin;
  UINT8       DigIn;
  UINT8       Type;
  UINT8       Subtype;
  EFI_STATUS  Status;
  BOOLEAN     Changed;

  Changed = FALSE;

  if (!Delta) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: sweep controller sid %u base 0x%x: key pad cell %u -> pad %u, "
      "flags 0x%x, RT_STS 0x%x, type 0x%x subtype 0x%x\n",
      Ctrl->Sid,
      Ctrl->Base,
      Ctrl->PinCell,
      Ctrl->Pad,
      Ctrl->Flags,
      Ctrl->Address,
      Ctrl->Type,
      Ctrl->Subtype
      ));
  }

  for (Pad = 0; Pad < UKE_GPIO_SWEEP_PINS; Pad++) {
    PadBase = Ctrl->Base + UKE_GPIO_ADDR_RANGE * Pad;

    Status = UkeSpmiReadByte (
               &mArb[Ctrl->ArbIndex],
               Ctrl->Sid,
               (UINT16)(PadBase + UKE_GPIO_REG_RT_STS),
               &RtSts
               );
    if (EFI_ERROR (Status)) {
      if (!Delta) {
        DEBUG ((
          DEBUG_WARN,
          "UkeButtonsDxe: sweep pad %u (gpio%u) reg 0x%x: no RT_STS (%r)\n",
          Pad,
          Pad + UKE_GPIO_PHYSICAL_OFFSET,
          PadBase + UKE_GPIO_REG_RT_STS,
          Status
          ));
      }

      continue;
    }

    if (Delta) {
      if (Ctrl->RtStsValid[Pad] && (Ctrl->RtSts[Pad] == RtSts)) {
        continue;
      }

      Changed = TRUE;
      if (Ctrl->RtStsValid[Pad]) {
        DEBUG ((
          DEBUG_WARN,
          "UkeButtonsDxe: sweep delta pad %u (gpio%u) reg 0x%x rt_sts 0x%x -> 0x%x%s\n",
          Pad,
          Pad + UKE_GPIO_PHYSICAL_OFFSET,
          PadBase + UKE_GPIO_REG_RT_STS,
          (UINT32)Ctrl->RtSts[Pad],
          (UINT32)RtSts,
          (Pad == Ctrl->Pad) ? " (the key pad)" : ""
          ));
      } else {
        DEBUG ((
          DEBUG_WARN,
          "UkeButtonsDxe: sweep delta pad %u (gpio%u) reg 0x%x rt_sts now readable, 0x%x%s\n",
          Pad,
          Pad + UKE_GPIO_PHYSICAL_OFFSET,
          PadBase + UKE_GPIO_REG_RT_STS,
          (UINT32)RtSts,
          (Pad == Ctrl->Pad) ? " (the key pad)" : ""
          ));
      }

      //
      // Re-baseline so a key held across several phases is reported once.
      //
      Ctrl->RtSts[Pad]      = RtSts;
      Ctrl->RtStsValid[Pad] = TRUE;
      continue;
    }

    //
    // Baseline pass: keep the raw byte first, then read the rest of the pad.
    //
    Ctrl->RtSts[Pad]      = RtSts;
    Ctrl->RtStsValid[Pad] = TRUE;

    EnCtl = 0;
    Mode  = 0;
    Pull  = 0;
    Vin   = 0;
    DigIn = 0;
    Type  = 0;
    Subtype = 0;
    if (!EFI_ERROR (UkeSpmiReadByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid,
                                     (UINT16)(PadBase + UKE_GPIO_REG_DIG_IN), &DigIn)) &&
        !EFI_ERROR (UkeSpmiReadByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid,
                                     (UINT16)(PadBase + UKE_GPIO_REG_EN_CTL), &EnCtl)) &&
        !EFI_ERROR (UkeSpmiReadByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid,
                                     (UINT16)(PadBase + UKE_GPIO_REG_MODE_CTL), &Mode)) &&
        !EFI_ERROR (UkeSpmiReadByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid,
                                     (UINT16)(PadBase + UKE_GPIO_REG_DIG_PULL), &Pull)) &&
        !EFI_ERROR (UkeSpmiReadByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid,
                                     (UINT16)(PadBase + UKE_GPIO_REG_DIG_VIN), &Vin)) &&
        !EFI_ERROR (UkeSpmiReadByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid,
                                     (UINT16)(PadBase + UKE_GPIO_REG_TYPE), &Type)) &&
        !EFI_ERROR (UkeSpmiReadByte (&mArb[Ctrl->ArbIndex], Ctrl->Sid,
                                     (UINT16)(PadBase + UKE_GPIO_REG_SUBTYPE), &Subtype)))
    {
      //
      // dir is printed rather than asserted on: 0 is the only value that makes RT_STS
      // the bond pad's level [LX] pinctrl-spmi-gpio.c:895-907, and the field is [1:0]
      // for an LV/MV pad, [6:4] for the non-LV/MV subtypes (:881 vs :889-891).
      //
      Dir = UkeGpioPadDir (UkeGpioIsLvMv (Subtype), Mode);

      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: sweep pad %u (gpio%u) reg 0x%x type 0x%x sub 0x%x (%a) "
        "rt_sts 0x%x en_ctl 0x%x mode 0x%x pull 0x%x vin 0x%x dig_in 0x%x dir %u%s%s%s\n",
        Pad,
        Pad + UKE_GPIO_PHYSICAL_OFFSET,
        PadBase,
        Type,
        Subtype,
        UkeGpioSubtypeName (Subtype),
        RtSts,
        EnCtl,
        Mode,
        Pull,
        Vin,
        DigIn,
        Dir,
        ((EnCtl & UKE_GPIO_EN_MASTER) == 0) ? " pad-not-enabled" :
        ((Dir != UKE_GPIO_MODE_DIGITAL_IN) ? " not-a-digital-input" : ""),
        ((DigIn & UKE_GPIO_LV_MV_DTEST_IN) != 0) ? " input-diverted-to-dtest" : "",
        (Pad == Ctrl->Pad) ? " <- the key pad" : ""
        ));
    } else {
      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: sweep pad %u (gpio%u) reg 0x%x rt_sts 0x%x (control registers "
        "unreadable)%s\n",
        Pad,
        Pad + UKE_GPIO_PHYSICAL_OFFSET,
        PadBase,
        RtSts,
        (Pad == Ctrl->Pad) ? " <- the key pad" : ""
        ));
    }
  }

  if (Delta && !Changed) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: sweep delta sid %u base 0x%x: no pad changed\n",
      Ctrl->Sid,
      Ctrl->Base
      ));
  }
}

/**
  The PON comparison.  These are the two keys that already work, so their RT_STS is
  printed next to the GPIO table on the same terms.
**/
STATIC
VOID
UkePmicSweepPon (
  IN UKE_PON_SLOT  *Pon,
  IN BOOLEAN       Delta
  )
{
  UINT8       RtSts;
  EFI_STATUS  Status;

  Status = UkeSpmiReadByte (
             &mArb[Pon->ArbIndex],
             Pon->Sid,
             (UINT16)(Pon->Base + UKE_PON_REG_RT_STS),
             &RtSts
             );
  if (EFI_ERROR (Status)) {
    if (!Delta) {
      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: sweep pon sid %u base 0x%x subtype 0x%x: no RT_STS (%r)\n",
        Pon->Sid,
        Pon->Base,
        Pon->Subtype,
        Status
        ));
    }

    return;
  }

  if (Delta) {
    if (Pon->RtStsValid && (Pon->RtSts == RtSts)) {
      return;
    }

    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: sweep delta pon sid %u base 0x%x rt_sts 0x%x -> 0x%x\n",
      Pon->Sid,
      Pon->Base,
      (UINT32)Pon->RtSts,
      (UINT32)RtSts
      ));
    Pon->RtSts      = RtSts;
    Pon->RtStsValid = TRUE;
    return;
  }

  Pon->RtSts      = RtSts;
  Pon->RtStsValid = TRUE;

  DEBUG ((
    DEBUG_WARN,
    "UkeButtonsDxe: sweep pon sid %u base 0x%x subtype 0x%x rt_sts 0x%x\n",
    Pon->Sid,
    Pon->Base,
    Pon->Subtype,
    (UINT32)RtSts
    ));
}

/**
  Every key, printed as the raw byte that was read and only then as the decoded state.
**/
STATIC
VOID
UkePmicSweepKeys (
  IN BOOLEAN  Delta
  )
{
  UINTN       Index;
  UINT8       Value;
  BOOLEAN     Pressed;
  EFI_STATUS  Status;

  for (Index = 0; Index < mKeyCount; Index++) {
    if (!mKey[Index].Used) {
      continue;
    }

    Status = UkeSpmiReadByte (
               &mArb[mKey[Index].ArbIndex],
               mKey[Index].Sid,
               mKey[Index].Address,
               &Value
               );
    if (EFI_ERROR (Status)) {
      if (!Delta) {
        DEBUG ((
          DEBUG_WARN,
          "UkeButtonsDxe: sweep key %u %a sid %u reg 0x%x: unreadable (%r)\n",
          Index,
          mKey[Index].Kind,
          mKey[Index].Sid,
          mKey[Index].Address,
          Status
          ));
      }

      continue;
    }

    if (Delta) {
      if (mKey[Index].BaselineValid && (mKey[Index].Baseline == Value)) {
        continue;
      }

      Pressed = (BOOLEAN)(((Value & mKey[Index].Bit) != 0) != mKey[Index].ActiveLow);
      DEBUG ((
        DEBUG_WARN,
        "UkeButtonsDxe: sweep delta key %u %a sid %u reg 0x%x raw 0x%x -> 0x%x bit 0x%x "
        "active %a -> now %a\n",
        Index,
        mKey[Index].Kind,
        mKey[Index].Sid,
        mKey[Index].Address,
        (UINT32)mKey[Index].Baseline,
        (UINT32)Value,
        (UINT32)mKey[Index].Bit,
        mKey[Index].ActiveLow ? "low" : "high",
        Pressed ? "pressed" : "released"
        ));
      mKey[Index].Baseline      = Value;
      mKey[Index].BaselineValid = TRUE;
      continue;
    }

    mKey[Index].Baseline      = Value;
    mKey[Index].BaselineValid = TRUE;

    Pressed = (BOOLEAN)(((Value & mKey[Index].Bit) != 0) != mKey[Index].ActiveLow);
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: sweep key %u %a scan 0x%x sid %u reg 0x%x raw 0x%x bit 0x%x "
      "active %a -> %a\n",
      Index,
      mKey[Index].Kind,
      mKey[Index].ScanCode,
      mKey[Index].Sid,
      mKey[Index].Address,
      (UINT32)Value,
      (UINT32)mKey[Index].Bit,
      mKey[Index].ActiveLow ? "low" : "high",
      Pressed ? "pressed" : "released"
      ));
  }
}

STATIC
VOID
UkePmicSweepAll (
  IN BOOLEAN  Delta
  )
{
  UINTN  Index;

  for (Index = 0; Index < mGpioCtrlCount; Index++) {
    if (mGpioCtrl[Index].Used) {
      UkePmicSweepGpio (&mGpioCtrl[Index], Delta);
    }
  }

  UkePmicSweepKeys (Delta);

  for (Index = 0; Index < mPonCount; Index++) {
    if (mPon[Index].Used) {
      UkePmicSweepPon (&mPon[Index], Delta);
    }
  }
}

/**
  Called from every poll: does at most UKE_SWEEP_PHASE_MAX delta sweeps, then nothing.
**/
STATIC
VOID
UkePmicSweepTick (
  VOID
  )
{
  UINT64  Due;

  if (!mSweepBaselineDone || (mSweepPhases >= UKE_SWEEP_PHASE_MAX)) {
    return;
  }

  Due = UkeSecondsToTicks (UKE_SWEEP_FIRST_SECONDS << mSweepPhases);
  if (Due == 0) {
    return;
  }

  if ((GetPerformanceCounter () - mSweepStart) < Due) {
    return;
  }

  mSweepPhases++;
  UkePmicSweepAll (TRUE);

  if (mSweepPhases >= UKE_SWEEP_PHASE_MAX) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: sweep finished (%u delta sweeps); no further PMIC register dump\n",
      mSweepPhases
      ));
  }
}

STATIC
CONST VOID *
UkeGetDeviceTree (
  VOID
  )
{
  EFI_HOB_GUID_TYPE  *Hob;
  UINT64             Dtb;

  Hob = GetFirstGuidHob (&gSiliciumEntryArgHobGuid);
  if (Hob == NULL) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: no entry argument HOB, no device tree\n"));
    return NULL;
  }

  Dtb = *(UINT64 *)GET_GUID_HOB_DATA (Hob);
  if ((Dtb == 0) || ((Dtb & 3) != 0) || (FdtCheckHeader ((VOID *)(UINTN)Dtb) != 0)) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: x0 0x%lx is not a device tree\n", Dtb));
    return NULL;
  }

  return (CONST VOID *)(UINTN)Dtb;
}

VOID
UkePmicKeyInit (
  VOID
  )
{
  CONST VOID  *Fdt;
  INT32       Root;
  INT32       Node;
  INT32       Next;
  UINTN       ArbIndex;
  UINTN       Index;

  if (mKeyState != UkeKeyStateUninitialised) {
    return;
  }

  mArbCount     = 0;
  mPmicCount    = 0;
  mKeyCount     = 0;
  mGpioCtrlCount = 0;
  mPonCount     = 0;
  mSweepPhases  = 0;

  Fdt = UkeGetDeviceTree ();
  if (Fdt == NULL) {
    mKeyState = UkeKeyStateDisabled;
    return;
  }

  Root = FdtPathOffset (Fdt, "/");
  if (Root < 0) {
    DEBUG ((DEBUG_WARN, "UkeButtonsDxe: device tree has no root node\n"));
    mKeyState = UkeKeyStateDisabled;
    return;
  }

  Node = FdtNodeOffsetByCompatible (Fdt, 0, "qcom,spmi-pmic-arb");
  while (Node >= 0) {
    UkeSpmiSetupArbiter (Fdt, Node, &ArbIndex);
    Next = FdtNodeOffsetByCompatible (Fdt, Node, "qcom,spmi-pmic-arb");
    if (Next <= Node) {
      break;
    }

    Node = Next;
  }

  if (mArbCount != 0) {
    UkeCollectGpioKeys (Fdt, Root);
  }

  if (mKeyCount == 0) {
    DEBUG ((
      DEBUG_WARN,
      "UkeButtonsDxe: no PMIC key could be described from the device tree; "
      "the panel keeps working without keys\n"
      ));
    mKeyState = UkeKeyStateDisabled;
    return;
  }

  DEBUG ((DEBUG_WARN, "UkeButtonsDxe: %u PMIC key(s) readable over SPMI\n", mKeyCount));

  //
  // One read per key, so the poll loop starts from the real state rather than from
  // "released": a key already held at boot is then reported on the next edge instead of
  // being swallowed.  An unreadable key is dropped here, which is not a failure of the
  // source - the other keys keep working.
  //
  for (Index = 0; Index < mKeyCount; Index++) {
    UINT8  Value;

    if (EFI_ERROR (UkeSpmiReadByte (
                     &mArb[mKey[Index].ArbIndex],
                     mKey[Index].Sid,
                     mKey[Index].Address,
                     &Value
                     )))
    {
      DEBUG ((DEBUG_WARN, "UkeButtonsDxe: key %u is not readable; dropped\n", Index));
      mKey[Index].Used = FALSE;
      continue;
    }

    mKey[Index].LastPressed =
      (BOOLEAN)(((Value & mKey[Index].Bit) != 0) != mKey[Index].ActiveLow);
  }

  //
  // The one-shot diagnostic sweep: everything the key decision rests on, raw, once.
  // It reads and logs; it writes no register and cannot fail the boot.
  //
  mSweepPerSecond = GetPerformanceCounterProperties (NULL, NULL);
  mSweepStart     = GetPerformanceCounter ();
  UkePmicSweepAll (FALSE);
  mSweepBaselineDone = TRUE;

  mKeyState = UkeKeyStateReady;
}

VOID
UkePmicKeyPoll (
  OUT UKE_PMIC_KEY_EVENTS  *Events
  )
{
  UINTN   Index;
  UINT8   Value;
  BOOLEAN Pressed;

  if (Events == NULL) {
    return;
  }

  Events->Count = 0;

  if (mKeyState == UkeKeyStateUninitialised) {
    UkePmicKeyInit ();
  }

  if (mKeyState != UkeKeyStateReady) {
    return;
  }

  for (Index = 0; Index < mKeyCount; Index++) {
    if (!mKey[Index].Used) {
      continue;
    }

    if (EFI_ERROR (UkeSpmiReadByte (
                     &mArb[mKey[Index].ArbIndex],
                     mKey[Index].Sid,
                     mKey[Index].Address,
                     &Value
                     )))
    {
      mConsecutiveFailures++;
      if (mConsecutiveFailures >= UKE_SPMI_FAILURE_LIMIT) {
        DEBUG ((
          DEBUG_WARN,
          "UkeButtonsDxe: %u consecutive SPMI failures; key source disabled\n",
          mConsecutiveFailures
          ));
        mKeyState = UkeKeyStateDisabled;
      }

      return;
    }

    mConsecutiveFailures = 0;
    Pressed              = (BOOLEAN)(((Value & mKey[Index].Bit) != 0) != mKey[Index].ActiveLow);

    if (Pressed && !mKey[Index].LastPressed && (Events->Count < UKE_PMIC_KEY_MAX)) {
      Events->Keys[Events->Count].ScanCode    = mKey[Index].ScanCode;
      Events->Keys[Events->Count].UnicodeChar = 0;
      Events->Count++;
    }

    mKey[Index].LastPressed = Pressed;
  }

  //
  // The bounded delta sweeps live here because this is the only place that runs after
  // the menu is up: a key held once the baseline has been taken shows up as a change
  // against it, which is what makes the next flash conclusive.
  //
  UkePmicSweepTick ();
}
