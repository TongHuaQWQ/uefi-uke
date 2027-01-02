/** @file
  uke USB log channel.

  The tablet has no accessible UART and no USB host driver, so until now the only
  way to read a boot log was a photograph of the panel.  The stock firmware does
  ship a USB *device* stack (Dwc3 function controller + UsbConfig + UsbMsd), and
  UsbMsdDxe hands any EFI_BLOCK_IO_PROTOCOL to the host as a mass storage LUN.
  This driver uses it twice over:

    * it publishes a small writable RAM block device ("UKE-LOG") whose contents
      are this driver's own log text, and
    * it offers the UFS LUNs the vendor UFSDxe brought up.

  Both are assigned to USB MSD LUNs and started a configurable number of seconds
  before ReadyToBoot, so the host sees them as plain disks: a `dd` of the UKE-LOG
  disk returns the text log, no photograph involved.

  The window is armed by PcdUkeUsbLogHoldSeconds; 0 skips the USB part (the
  diagnostics are still logged).  Volume-up ends the window early, matching the
  vendor MassStorage application.

  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>

#include <Guid/EventGroup.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>
#include <Library/CacheMaintenanceLib.h>
#include <Library/IoLib.h>
#include <Library/PcdLib.h>
#include <Library/DxeServicesTableLib.h>
#include <Library/PrintLib.h>
#include <Library/UefiBootServicesTableLib.h>
#include <Library/UefiDriverEntryPoint.h>
#include <UkePramLog.h>
#include <Library/UefiLib.h>
#include <Library/DevicePathLib.h>
#include <Protocol/BlockIo.h>
#include <Protocol/DevicePath.h>
#include <Protocol/SimpleTextIn.h>

#include "UkePersist.h"

//
// The QcomPkg USB headers cannot be included here: EFIUsbfnIo.h pulls in
// Protocol/EFIUsbEx.h, which redefines the MdePkg USB descriptors.  The two
// pieces this driver needs are small, so they are declared locally from
// QcomPkg.dec / Protocol/EFIUsbMsd.h instead.
//
typedef struct _UKE_USB_MSD_PROTOCOL UKE_USB_MSD_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *UKE_MSD_ASSIGN_BLK_IO) (
  IN UKE_USB_MSD_PROTOCOL  *This,
  IN EFI_BLOCK_IO_PROTOCOL *BlkIo,
  IN UINT32                 Lun
  );

typedef
EFI_STATUS
(EFIAPI *UKE_MSD_QUERY_MAX_LUN) (
  IN  UKE_USB_MSD_PROTOCOL *This,
  OUT UINT8                *Count
  );

typedef
EFI_STATUS
(EFIAPI *UKE_MSD_SIMPLE) (
  IN UKE_USB_MSD_PROTOCOL *This
  );

//
// Layout and order from QcomPkg/Include/Protocol/EFIUsbMsd.h.
//
struct _UKE_USB_MSD_PROTOCOL {
  UINT32                  Revision;
  UKE_MSD_ASSIGN_BLK_IO   AssignBlkIoHandle;
  UKE_MSD_QUERY_MAX_LUN   QueryMaxLun;
  UKE_MSD_SIMPLE          EventHandler;
  UKE_MSD_SIMPLE          StartDevice;
  UKE_MSD_SIMPLE          StopDevice;
  VOID                    *GetDeviceSpeed;
  VOID                    *UnmountHandle;
  VOID                    *MountHandle;
  VOID                    *FindPartitions;
};

STATIC EFI_GUID  mUsbMsdProtocolGuid = {
  0xC8591FAF, 0xDBCC, 0x479E, { 0x9E, 0xF2, 0xFD, 0x08, 0x5B, 0xC3, 0x7B, 0xC7 }
};

STATIC EFI_GUID  mUsbfnIoProtocolGuid = {
  0x32D2963A, 0xFE5D, 0x4F30, { 0xB6, 0x33, 0x6E, 0x5D, 0xC5, 0x58, 0x03, 0xCC }
};

#define UKE_LOG_BLOCK_SIZE  EFI_PAGE_SIZE
#define UKE_LOG_BLOCKS      256 /* 1 MiB of text: UEFI phase + the previous boot */
#define UKE_PRAM_TEXT_MAX   (192 * 1024) /* how much of the pram window we copy */
#define UKE_PANEL_HEAD_LINES 12          /* earliest kept lines, where early-boot probes land */
#define UKE_PANEL_TAIL_LINES 24          /* newest kept lines, where a panic lands */
#define UKE_PANEL_LINES      UKE_PANEL_TAIL_LINES
#define UKE_LOG_MAX_LUNS    8
//
// Linux pstore: struct persistent_ram_buffer { u32 sig; u32 start; u32 size; u8 data[]; }
// with sig = 0x43474244 ("DBRG"), the same record UkeLastLog.c writes from the kernel side.
//
#define UKE_RAMOOPS_SIG     0x43474244U
typedef struct {
  UINT32  Sig;
  UINT32  Start;
  UINT32  Size;
} UKE_RAMOOPS_HEADER;
#define UKE_LOG_LINE_MAX    200

//
// UFS logical unit device paths, from QcomPkg.dec (gEfiUfsLUnGuid): the vendor
// UFSDxe tags each LUN's device path with one of these.
//
STATIC EFI_GUID  mUfsLuGuid[UKE_LOG_MAX_LUNS] = {
  { 0x860845C1, 0xBE09, 0x4355, { 0x8B, 0xC1, 0x30, 0xD6, 0x4F, 0xF8, 0xE6, 0x3A } },
  { 0x8D90D477, 0x39A3, 0x4A38, { 0xAB, 0x9E, 0x58, 0x6F, 0xF6, 0x9E, 0xD0, 0x51 } },
  { 0xEDF85868, 0x87EC, 0x4F77, { 0x9C, 0xDA, 0x5F, 0x10, 0xDF, 0x2F, 0xE6, 0x01 } },
  { 0x1AE69024, 0x8AEB, 0x4DF8, { 0xBC, 0x98, 0x00, 0x32, 0xDB, 0xDF, 0x50, 0x24 } },
  { 0xD33F1985, 0xF107, 0x4A85, { 0xBE, 0x38, 0x68, 0xDC, 0x7A, 0xD3, 0x2C, 0xEA } },
  { 0x4BA1D05F, 0x088E, 0x483F, { 0xA9, 0x7E, 0xB1, 0x9B, 0x9C, 0xCF, 0x59, 0xB0 } },
  { 0x4ACF98F6, 0x26FA, 0x44D2, { 0x81, 0x32, 0x28, 0x2F, 0x2D, 0x19, 0xA4, 0xC5 } },
  { 0x8598155F, 0x34DE, 0x415C, { 0x8B, 0x55, 0x84, 0x3E, 0x33, 0x22, 0xD3, 0x6F } },
};

STATIC CONST CHAR8  *mUfsLuName[UKE_LOG_MAX_LUNS] = {
  "UFS-LU0", "UFS-LU1", "UFS-LU2", "UFS-LU3",
  "UFS-LU4", "UFS-LU5", "UFS-LU6", "UFS-LU7",
};

STATIC EFI_GUID  mUkeLogDiskGuid = {
  0x75B0C3A1, 0x1D2E, 0x4C3B, { 0x9F, 0x6A, 0x11, 0x2C, 0x88, 0x40, 0x5E, 0xD7 }
};

#pragma pack(1)
typedef struct {
  VENDOR_DEVICE_PATH        Vendor;
  EFI_DEVICE_PATH_PROTOCOL  End;
} UKE_LOG_DEVICE_PATH;
#pragma pack()

STATIC UKE_LOG_DEVICE_PATH  mDevicePath;

//
// The media the host reads, so appending a line here is visible to the next host
// read: the boot log is served live.
//
STATIC CHAR8                  mLog[UKE_LOG_BLOCKS * UKE_LOG_BLOCK_SIZE];
STATIC UINTN                  mLogLen;
STATIC EFI_BLOCK_IO_MEDIA     mLogMedia;
STATIC EFI_BLOCK_IO_PROTOCOL  mLogBlockIo;

//
// State the kernel's QcomXnuUsbDebug module checks before it touches the
// controller (drivers/QcomXnuUsbDebug/soc/QcomUsbQualify.c): powered GDSC,
// de-asserted reset, ungated USB clocks, a readable DWC3 core, and a device
// controller that is halted rather than left running by the firmware.  The GCC
// and DWC3 numbers are the ones soc/Uke.h carries, themselves from the live DT
// (gcc: clock-controller@100000 reg <0x100000 0x1f4200>, dwc3 at 0xa600000).
//
// The order below is the qualifier's order on purpose: reading the DWC3 window
// before the power domain and its clocks are proven is how a "probe" becomes a
// bus hang with no log at all.
//
#define UKE_QUD_GCC_BASE          0x00100000
#define UKE_QUD_DWC3_BASE         0x0A600000
#define UKE_QUD_GCC_BCR           0x39000
#define UKE_QUD_GCC_GDSCR         0x39004
#define UKE_QUD_GCC_CFG_GDSCR     0x39008
#define UKE_QUD_DWC3_GCTL         0xC110
#define UKE_QUD_DWC3_GSNPSID      0xC120
#define UKE_QUD_DWC3_GUSB2PHYCFG  0xC200
#define UKE_QUD_DWC3_DCFG         0xC700
#define UKE_QUD_DWC3_DCTL         0xC704
#define UKE_QUD_DWC3_DSTS         0xC70C
#define UKE_QUD_DCTL_RUN_STOP     (1U << 31)
#define UKE_QUD_DSTS_DEVCTRLHLT   (1U << 22)
#define UKE_QUD_CFG_GDSCR_POWER_UP_COMPLETE  (1U << 16)
#define UKE_QUD_CBCR_COUNT        5
#define UKE_QUD_CBCR_REQUIRED     3   /* eUSB2 only: the two SuperSpeed branches stay off */
#define UKE_QUD_CBCR_CLK_OFF      (1U << 31)
#define UKE_QUD_CBCR_ENABLE       (1U << 0)
#define UKE_QUD_GDSCR_PWR_ON      (1U << 31)
#define UKE_QUD_GDSCR_TIMEOUT     (1U << 30)
#define UKE_QUD_GDSCR_EN_REST_WAIT  (0xFU << 20)
#define UKE_QUD_GDSCR_EN_FEW_WAIT   (0xFU << 16)
#define UKE_QUD_GDSCR_CLK_DIS_WAIT  (0xFU << 12)
#define UKE_QUD_GDSCR_SW_OVERRIDE   (1U << 2)
#define UKE_QUD_GDSCR_HW_CONTROL    (1U << 1)
#define UKE_QUD_GDSCR_SW_COLLAPSE   (1U << 0)
#define UKE_QUD_GDSCR_EN_REST_VAL   0x2U   /* gdsc.c:37 EN_REST_WAIT_VAL */
#define UKE_QUD_GDSCR_EN_FEW_VAL    0x8U   /* gdsc.c:38 EN_FEW_WAIT_VAL  */
#define UKE_QUD_GDSCR_CLK_DIS_VAL   0x2U   /* gdsc.c:39 CLK_DIS_WAIT_VAL */
#define UKE_QUD_GDSCR_EN_REST_SHIFT 20
#define UKE_QUD_GDSCR_EN_FEW_SHIFT  16
#define UKE_QUD_GDSCR_CLK_DIS_SHIFT 12
#define UKE_QUD_GDSC_WAIT_US      500       /* gdsc.c:49 TIMEOUT_US */
/* eUSB2 PHY window (PHY_SS): 0x088e3000 + 0x154 of registers.  Offsets and the
 * expected steady-state values come from work/re/data/eusb2-phy-init-19mhz.json
 * through 2026-11-14-usb-port-patch-proposals.md A2; the base is the live DT's
 * usb_phy node and is already claimed as device memory by MemoryMapLib's
 * "PERIPH_SS 0x08800000 + 0x00100000" run. */
/* The two AXI branches the vendor's own notes name when a QSCRATCH access never
 * completes: gcc_cfg_noc_usb3_prim_axi_clk (0x39088) and gcc_aggre_usb3_prim_axi_clk
 * (0x3908c).  They are deliberately NOT among the five CBCRs the kernel's qualifier
 * inspects, so a halted AXI path would be invisible to it. */
#define UKE_QUD_GCC_CBCR_AXI_CFG_NOC   0x39088
#define UKE_QUD_GCC_CBCR_AXI_AGGRE     0x3908C
/* QSCRATCH HS_PHY_CTRL inside the USB3 wrapper: the one register the kernel's
 * acquire_vbus() reads, writes and reads back. */
#define UKE_QUD_QSCRATCH_HS_PHY_CTRL   0xF8810
/* UTMI_OTG_VBUS_VALID BIT(20) | SW_SESSVLD_SEL BIT(28): the two bits dwc3-msm sets on
 * this wrapper so the device controller sees a session.  Set here because the kernel's
 * acquire_vbus() has to write them and that write is the one action in the whole PH=14
 * block that this boot never observed completing: acquire_phy()'s three conditions hold,
 * the QSCRATCH read works, and only the write is left.  With both bits already set the
 * kernel takes its early-return branch (QcomXnuUsbDebug.c:1221) and never touches it. */
#define UKE_QUD_QSCRATCH_VBUS_MASK     ((1U << 20) | (1U << 28))
/* The words work/re/docs/2026-11-14-usb-core-start-connect-gaps.md needs before the kernel
 * can allocate TX FIFOs or program the core clock: GHWPARAMS0/1/7 (mode, EN_PWROPT, transmit
 * RAM1 depth, mdwidth), the four GTXFIFOSIZ words the ABL/vendor left behind, and the whole
 * usb30_prim_master_clk_src RCG block (reg 0x3902c, mnd_width 8).  All read-only. */
#define UKE_QUD_DWC3_GHWPARAMS0       0xC140
#define UKE_QUD_DWC3_GHWPARAMS1       0xC148
#define UKE_QUD_DWC3_GHWPARAMS7       0xC15C
#define UKE_QUD_DWC3_GCTL             0xC110
#define UKE_QUD_DWC3_DCFG             0xC700
#define UKE_QUD_DWC3_GTXFIFOSIZ(n)    (0xC300u + 4u * (n))
#define UKE_QUD_GCC_RCG_CMD           0x3902C
#define UKE_QUD_GCC_RCG_CFG           0x39030
#define UKE_QUD_GCC_RCG_M             0x39034
#define UKE_QUD_GCC_RCG_N             0x39038
#define UKE_QUD_GCC_RCG_D             0x3903C
#define UKE_QUD_PHY_BASE             0x088E3000
#define UKE_QUD_PHY_UTMI_CTRL0       0x03C
#define UKE_QUD_PHY_UTMI_CTRL5       0x050
#define UKE_QUD_PHY_CTRL_COMMON0     0x054
#define UKE_QUD_PHY_CFG_CTRL1        0x058
#define UKE_QUD_PHY_CTRL2            0x064
#define UKE_QUD_PHY_CFG0             0x094
/* EUD (embedded USB debugger) enable/status.  From the phy-msm-snps-eusb2 DT node's
 * reg-names "eud_enable_reg" / "eud_detect_reg": <0x88e2000 0x4 0xc278000 0x4>.
 * eud_enable_reg bit0 = EUD debug mode active, and the vendor PHY driver skips all
 * register programming when it is set in device mode. */
#define UKE_QUD_PHY_EUD_ENABLE_REG   0x088E2000
#define UKE_QUD_PHY_EUD_DETECT_REG   0x0C278000
/* The eUSB2 PHY node's reg is <0x88e3000 0x154> (live.dts:16039), i.e. 344 bytes = 85
 * words.  Dumped whole because the vendor's 19.2 MHz init sequence (78 ops,
 * work/re/data/eusb2-phy-init-19mhz.json -> work/re/include/eusb2-phy-init-uke.h)
 * writes scattered offsets across exactly this window: comparing today's words
 * against that table answers "did the vendor stack already initialise this PHY",
 * which decides whether the kernel has to run the sequence itself. */
#define UKE_QUD_PHY_WORDS            85U   /* 0x154 / 4 */
#define UKE_QUD_PHY_HEAD_WORDS       80U   /* 10 lines of 8 */
#define UKE_QUD_PHY_TAIL_WORDS        5U   /* the remaining 0x140..0x150 */
/* QSCRATCH GENERAL_CFG and its three named bits.  Offsets and bit numbers are the
 * mainline glue's: drivers/usb/dwc3/dwc3-qcom.c:33-36 (QSCRATCH_GENERAL_CFG 0x08,
 * PIPE_UTMI_CLK_SEL BIT(0), PIPE3_PHYSTATUS_SW BIT(3), PIPE_UTMI_CLK_DIS BIT(8)).
 * QSCRATCH itself is the wrapper window base 0x0a6f8800 = DWC3_BASE + 0xf8800, which
 * is why HS_PHY_CTRL above is 0xf8810 (dwc3-qcom.c:26 QSCRATCH_HS_PHY_CTRL 0x10).
 * dwc3_qcom_select_utmi_clk() writes these only for qcom,select-utmi-as-pipe-clk
 * boards; uke does not set that property, so on this board the expected steady state
 * is "not selected" and the PIPE clock has to come from the QMP SS PHY. */
#define UKE_QUD_QSCRATCH_GENERAL_CFG  0xF8808
#define UKE_QUD_QSCRATCH_UTMI_CLK_SEL (1U << 0)
#define UKE_QUD_QSCRATCH_PHYSTATUS_SW (1U << 3)
#define UKE_QUD_QSCRATCH_UTMI_CLK_DIS (1U << 8)
/* The clock registers that decide whether a PIPE clock exists at all.  Names and
 * offsets are from work/re/data/gcc-cliffs-register-map.json:
 *   gcc_usb3_prim_phy_pipe_clk      0x39068  (branch: enable BIT(0), CLK_OFF BIT(31))
 *   gcc_usb3_prim_phy_pipe_clk_src  0x3906c  (single-word source mux)
 *   gcc_usb3_prim_phy_aux_clk_src   0x39070  (RCG cmd word)
 *   gcc_usb30_prim_mock_utmi_clk_src       0x39044  (RCG cmd word)
 *   gcc_usb30_prim_mock_utmi_postdiv_clk_src 0x3905c (RCG cmd word)
 * Only 0x39068 is a CBCR with a halt bit; the rest are printed as raw source words so
 * nobody has to guess a divider field out of them. */
#define UKE_QUD_GCC_CBCR_PIPE_CLK      0x39068
#define UKE_QUD_GCC_SRC_PIPE_CLK       0x3906C
#define UKE_QUD_GCC_SRC_AUX_CLK        0x39070
#define UKE_QUD_GCC_SRC_MOCK_UTMI      0x39044
#define UKE_QUD_GCC_SRC_MOCK_UTMI_POST 0x3905C
/* The QMP SuperSpeed/DP combo PHY window (live.dts:16054-16072).  Its register
 * offsets are the node's own qcom,qmp-phy-reg-offset list (live.dts:16069), printed
 * by index because the index-to-name mapping belongs to the vendor PHY driver and is
 * NOT established here.  0xffff in that list means "offset not present". */
#define UKE_QUD_QMP_BASE              0x088E8000
#define UKE_QUD_QMP_OFFSET_COUNT      13
#define UKE_QUD_GDSC_WAIT_MS      200
#define UKE_QUD_RESET_WAIT_MS     20
#define UKE_QUD_CBCR_WAIT_MS      20

STATIC CONST UINT32  mQudCbcrOffset[UKE_QUD_CBCR_COUNT] = {
  0x39018, 0x39024, 0x39028, 0x39060, 0x39064
};

STATIC CONST UINT32  mQudQmpOffset[UKE_QUD_QMP_OFFSET_COUNT] = {
  0x1C14, 0x1F08, 0x1F14, 0x1C40, 0x1C00, 0x1C44,
  0xFFFF,
  0x08, 0x04, 0x1C, 0x00, 0x10, 0x1E00
};

STATIC
VOID
Log (
  IN CONST CHAR8  *Format,
  ...
  );


/**
  Publish this firmware's log as a Linux ramoops console record.

  The USB log disk needs the vendor function stack, which does not survive on this board
  yet, so the log had no way out that did not involve photographing the panel. Android,
  however, maps the ramoops region described by its own device tree

      ramoops_mem: ramoops_region { reg = <0x00 0xa7000000 0x00 0x400000>;
                                    console-size = <0x200000>; pmsg-size = <0x200000>; }

  and pstore reads the *previous* boot's console zone out of it on the next start. The
  frame buffer volume occupies 0xA7100000 and up, so the first megabyte of that zone is
  free for this firmware. A record is a persistent_ram_buffer header (sig "DBRG", start,
  size) followed by the text; pstore hands it to userspace as /sys/fs/pstore/... .

  With a root adb shell that turns a failed boot into a readable log:

      adb shell su -c 'ls -l /sys/fs/pstore/'
      adb shell su -c 'cat /sys/fs/pstore/dmesg-ramoops-0'

  Only the text this driver keeps is copied, and the window is written back before the
  hand-off so a reset cannot leave it in the cache.
**/
STATIC
VOID
UkeRamoopsPublish (
  VOID
  )
{
  EFI_STATUS                       Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  UINT64                           Base;
  UINT64                           Size;
  UINT32                           Capacity;
  UINTN                            Copy;
  volatile UINT32                  *Header;
  CHAR8                            *Data;

  Base     = PcdGet64 (PcdUkeRamoopsBase);
  Capacity = PcdGet32 (PcdUkeRamoopsSize);
  if ((Base == 0) || (Capacity < 4096)) {
    return;
  }

  Status = gDS->GetMemorySpaceDescriptor ((EFI_PHYSICAL_ADDRESS)Base, &Descriptor);
  if (EFI_ERROR (Status)) {
    Log ("ramoops: 0x%lx not described %r", Base, Status);
    return;
  }

  Size = (mLogLen < (Capacity - 32)) ? mLogLen : (Capacity - 32);
  if (Size == 0) {
    return;
  }

  Header    = (volatile UINT32 *)(UINTN)Base;
  Data      = (CHAR8 *)(UINTN)(Base + sizeof (UKE_RAMOOPS_HEADER));
  Copy      = (UINTN)Size;

  Log ("ramoops: publishing %u of %u bytes at 0x%lx", Copy, mLogLen, Base);
  CopyMem (Data, mLog, Copy);
  Header[0] = UKE_RAMOOPS_SIG;
  Header[1] = 0;              /* start: this is a single record, not a ring */
  Header[2] = (UINT32)Copy;   /* size */
  WriteBackDataCacheRange ((VOID *)(UINTN)Base, (UINTN)sizeof (UKE_RAMOOPS_HEADER) + Copy);
  Log ("ramoops: written back");
}

STATIC
UINTN
UkeUsbRunningClocks (
  IN CONST UINT32  *Cbcr
  )
{
  UINTN  Index;
  UINTN  Running;

  Running = 0;
  for (Index = 0; Index < UKE_QUD_CBCR_REQUIRED; Index++) {
    if ((Cbcr[Index] & UKE_QUD_CBCR_CLK_OFF) == 0) {
      Running++;
    }
  }

  return Running;
}

STATIC
BOOLEAN
UkeUsbCoreReady (
  IN UINT32        Bcr,
  IN UINT32        CfgGdscr,
  IN CONST UINT32  *Cbcr
  )
{
  return ((Bcr & 1U) == 0) &&
         ((CfgGdscr & UKE_QUD_CFG_GDSCR_POWER_UP_COMPLETE) != 0) &&
         (UkeUsbRunningClocks (Cbcr) == UKE_QUD_CBCR_REQUIRED);
}

/**
  Snapshot of the USB30 wrapper and the eUSB2 PHY this firmware is
  about to hand to the kernel.

  This replaces the previous UkeUsbPowerOn(), which wrote CFG_GDSCR and the
  block reset.  Two independent findings retired that write:

    * the vendor never lets DWC3 own the GDSC on this board - dwc3-msm skips its
      whole GDSC path (ahb2phy_base resource missing) and the domain is opened
      once by the GCC probe through qcom,proxy-consumer-enable and held for the
      life of the boot (see work/re/docs/2026-11-14-usb-port-patch-proposals.md
      A1 and 2026-11-14-factory-package-vendor-interfaces.md);
    * the measurement agrees: this firmware's own earlier probe already read
      cfg_gdscr=04070000, i.e. POWER_UP_COMPLETE BIT(16) set, before anything of
      ours touched it.

  So the state was never missing, and a write here can only damage it - which is
  exactly what b204's bad write did (that boot's probe reported pwr=0 clocks=1/3
  while every other boot reports powered=1 clocks=3/3).

  What is still unknown is the PHY: the kernel's USB component now reaches its
  VBUS checkpoint and stops there, so the next question is whether the inherited
  eUSB2 PHY is in device mode and already initialised by the vendor firmware.
  Six read-only registers answer that, at the offsets and with the expected
  steady-state values tabulated in 2026-11-14-usb-port-patch-proposals.md A2 and
  derived from eusb2-phy-init-19mhz.json:

    +0x3c UTMI_CTRL0    SLEEPM               (expected 1)
    +0x50 UTMI_CTRL5    POR                  (expected 0)
    +0x54 HS_PHY_CTRL_COMMON0 PHY_ENABLE=1, SIDDQ_SEL=1, SIDDQ=0,
                              RETENABLEN=1, FSEL=0
    +0x58 CFG_CTRL_1    PLL_CPBIAS_CNTRL     (expected whole word 0)
    +0x64 HS_PHY_CTRL2  USB2_SUSPEND_N_SEL=0 (VBUS_DET_EXT_SEL set by the sequence)
    +0x94 CFG0          CMN_CTRL_OVERRIDE_EN (expected 0)

  Read the controller or PHY only when GCC reports that the hardware is ready.
**/
STATIC
VOID
UkeUsbSnapshot (
  VOID
  )
{
  UINT32   Bcr;
  UINT32   Cbcr[UKE_QUD_CBCR_COUNT];
  UINT32   CfgGdscr;
  UINT32   Common0;
  UINT32   Ctrl0;
  UINT32   Ctrl1;
  UINT32   Ctrl2;
  UINT32   Ctrl5;
  UINT32   PhyCfg0;
  UINT32   Gdscr;
  UINTN    Index;

  Bcr      = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_BCR);
  Gdscr    = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_GDSCR);
  CfgGdscr = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_CFG_GDSCR);
  for (Index = 0; Index < UKE_QUD_CBCR_COUNT; Index++) {
    Cbcr[Index] = MmioRead32 (UKE_QUD_GCC_BASE + mQudCbcrOffset[Index]);
  }

  Log (
       "UKE-USBST: bcr=%08x gdscr=%08x cfg_gdscr=%08x power_up_complete=%u pwr_on=%u",
       Bcr,
       Gdscr,
       CfgGdscr,
       (UINTN)((CfgGdscr & UKE_QUD_CFG_GDSCR_POWER_UP_COMPLETE) ? 1 : 0),
       (UINTN)((Gdscr & UKE_QUD_GDSCR_PWR_ON) ? 1 : 0)
       );
  Log (
       "UKE-USBST: cbcr %08x %08x %08x %08x %08x halted=%u%u%u%u%u",
       Cbcr[0],
       Cbcr[1],
       Cbcr[2],
       Cbcr[3],
       Cbcr[4],
       (UINTN)((Cbcr[0] & UKE_QUD_CBCR_CLK_OFF) ? 1 : 0),
       (UINTN)((Cbcr[1] & UKE_QUD_CBCR_CLK_OFF) ? 1 : 0),
       (UINTN)((Cbcr[2] & UKE_QUD_CBCR_CLK_OFF) ? 1 : 0),
       (UINTN)((Cbcr[3] & UKE_QUD_CBCR_CLK_OFF) ? 1 : 0),
       (UINTN)((Cbcr[4] & UKE_QUD_CBCR_CLK_OFF) ? 1 : 0)
       );

  if (!UkeUsbCoreReady (Bcr, CfgGdscr, Cbcr)) {
    Log ("UKE-USBST: skip PHY and DWC3 probe (controller not ready)");
    return;
  }

  Ctrl0     = MmioRead32 (UKE_QUD_PHY_BASE + UKE_QUD_PHY_UTMI_CTRL0);
  Ctrl5     = MmioRead32 (UKE_QUD_PHY_BASE + UKE_QUD_PHY_UTMI_CTRL5);
  Common0   = MmioRead32 (UKE_QUD_PHY_BASE + UKE_QUD_PHY_CTRL_COMMON0);
  Ctrl1     = MmioRead32 (UKE_QUD_PHY_BASE + UKE_QUD_PHY_CFG_CTRL1);
  Ctrl2     = MmioRead32 (UKE_QUD_PHY_BASE + UKE_QUD_PHY_CTRL2);
  PhyCfg0   = MmioRead32 (UKE_QUD_PHY_BASE + UKE_QUD_PHY_CFG0);

  Log (
       "UKE-PHY: ctrl0=%08x sleepm=%u ctrl5=%08x por=%u cfg0=%08x override=%u",
       Ctrl0,
       (UINTN)(Ctrl0 & 1U),
       Ctrl5,
       (UINTN)((Ctrl5 >> 1) & 1U),
       PhyCfg0,
       (UINTN)((PhyCfg0 >> 1) & 1U)
       );
  Log (
       "UKE-PHY: common0=%08x phy_en=%u siddq_sel=%u siddq=%u reten=%u fsel=%u",
       Common0,
       (UINTN)(Common0 & 1U),
       (UINTN)((Common0 >> 1) & 1U),
       (UINTN)((Common0 >> 2) & 1U),
       (UINTN)((Common0 >> 3) & 1U),
       (UINTN)((Common0 >> 4) & 7U)
       );
  Log (
       "UKE-PHY: ctrl2=%08x suspend_n_sel=%u vbus_det_ext=%u cfg_ctrl1=%08x",
       Ctrl2,
       (UINTN)((Ctrl2 >> 3) & 1U),
       (UINTN)((Ctrl2 >> 4) & 1U),
       Ctrl1
       );

  /* Two more read-only questions, both aimed at the kernel component's PH=14 stop
   * (QCOM_USB_DEBUG_DIAG_VBUS, i.e. the last checkpoint before acquire_phy()/
   * acquire_vbus(); E=22 PHY_LEASE_FAILED or E=17 VBUS_FAILED follows it).
   *
   * 1) EUD.  The vendor's msm_eusb2_phy_init() begins with is_eud_debug_mode_active(),
   *    which is readl(eud_enable_reg) & 1 with eud_enable_reg = 0x088e2000
   *    (phy-msm-snps-eusb2.ko; DT reg-names "eud_enable_reg").  When EUD debug mode is
   *    active in device mode the driver powers the PHY, enables its clocks, runs the
   *    repeater setup and RETURNS - it never programs a single PHY register.  So if eud=1
   *    the six UKE-PHY words above are meaningless as a device-mode proof, and the
   *    "PHY is not initialised" reading is a false alarm.
   *
   * 2) The two inherited-state levers the VBUS checkpoint actually tests:
   *      phy_core_halted()  = DCTL.RUN_STOP clear && DSTS.DEVCTRLHLT set
   *      halt_inherited()   = DCTL.RUN_STOP clear
   *    and the vendor's own comment is that with GUSB2PHYCFG.SUSPHY (bit6) set,
   *    DSTS.CtrlDevHalt never asserts.  Printing all three words separates "the core is
   *    running" from "the halt never asserted because SUSPHY/ENBLSLPM are set".
   *
   * Nothing is written here. */
  {
    UINT32 EudEnable  = MmioRead32 (UKE_QUD_PHY_EUD_ENABLE_REG);
    UINT32 EudDetect  = MmioRead32 (UKE_QUD_PHY_EUD_DETECT_REG);
    UINT32 PhyCfg     = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GUSB2PHYCFG);
    UINT32 Dctl       = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DCTL);
    UINT32 Dsts       = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DSTS);

    Log (
         "UKE-PHY: eud_enable=%08x eud=%u eud_detect=%08x phy_init_skipped_by_eud=%u",
         EudEnable,
         (UINTN)(EudEnable & 1U),
         EudDetect,
         (UINTN)(EudEnable & 1U)
         );
    Log (
         "UKE-HALT: gusb2phycfg=%08x susphy=%u enblslpm=%u dctl=%08x run_stop=%u dsts=%08x devctrlhlt=%u usblnkst=%u",
         PhyCfg,
         (UINTN)((PhyCfg >> 6) & 1U),
         (UINTN)((PhyCfg >> 8) & 1U),
         Dctl,
         (UINTN)((Dctl >> 0) & 1U),
         Dsts,
         (UINTN)((Dsts >> 22) & 1U),
         (UINTN)((Dsts >> 18) & 15U)
         );
  }

  /* Everything above says the hand-off state is exactly what the kernel's qualifier
   * asks for: powered GDSC, five running branches, a halted core in U0.  Yet that boot
   * stopped at the VBUS checkpoint (PH=14 on the card) with E=0, i.e. it never took a
   * failure branch - and the step that follows that checkpoint is acquire_vbus(), whose
   * only bus access is QSCRATCH at 0xA6F8810.  An access that never completes looks
   * precisely like that, so print the register itself and the two AXI branches the
   * vendor names for this symptom.  Read-only; this firmware has been reading the same
   * wrapper window all boot. */
  {
    UINT32 AxiCfg   = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_CBCR_AXI_CFG_NOC);
    UINT32 AxiAggre = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_CBCR_AXI_AGGRE);
    UINT32 Qs       = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_QSCRATCH_HS_PHY_CTRL);

    Log (
         "UKE-AXI: cfg_noc=%08x halted=%u aggre=%08x halted=%u",
         AxiCfg,
         (UINTN)((AxiCfg & UKE_QUD_CBCR_CLK_OFF) ? 1 : 0),
         AxiAggre,
         (UINTN)((AxiAggre & UKE_QUD_CBCR_CLK_OFF) ? 1 : 0)
         );
    Log (
         "UKE-QS: hs_phy_ctrl=%08x utmi_otg_vbus_valid=%u sw_sessvld_sel=%u",
         Qs,
         (UINTN)((Qs >> 20) & 1U),
         (UINTN)((Qs >> 28) & 1U)
         );

    if (PcdGet32 (PcdUkeUsbTimerProbe) != 0) {
      UINT64  Freq;
      UINT64  VirtStart;
      UINT64  VirtEnd;
      UINT64  PhysStart;
      UINT64  PhysEnd;
      UINT64  VirtCtl;

      __asm__ volatile ("isb; mrs %0, cntfrq_el0" : "=r" (Freq));
      __asm__ volatile ("isb; mrs %0, cntvct_el0" : "=r" (VirtStart));
      __asm__ volatile ("isb; mrs %0, cntpct_el0" : "=r" (PhysStart));
      __asm__ volatile ("isb; mrs %0, cntv_ctl_el0" : "=r" (VirtCtl));
      gBS->Stall (10000);
      __asm__ volatile ("isb; mrs %0, cntvct_el0" : "=r" (VirtEnd));
      __asm__ volatile ("isb; mrs %0, cntpct_el0" : "=r" (PhysEnd));

      Log ("UKE-TMR: cntfrq=%lu cntv_ctl=%08x", Freq, (UINT32)VirtCtl);
      Log ("UKE-TMR: virt %lu -> %lu delta=%lu want=%lu",
           VirtStart, VirtEnd, VirtEnd - VirtStart,
           (Freq != 0) ? (Freq / 100U) : 0);
      Log ("UKE-TMR: phys %lu -> %lu delta=%lu want=%lu",
           PhysStart, PhysEnd, PhysEnd - PhysStart,
           (Freq != 0) ? (Freq / 100U) : 0);
    }

    if (PcdGet32 (PcdUkeUsbCoreProbe) != 0) {
      UINT32 Hw0  = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GHWPARAMS0);
      UINT32 Hw1  = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GHWPARAMS1);
      UINT32 Hw7  = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GHWPARAMS7);
      UINT32 Gctl = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GCTL);
      UINT32 Dcfg = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DCFG);

      /* GHWPARAMS0.MODE (bits1:0): 0 = gadget, 1 = host, 2 = DRD.  EN_PWROPT is
       * GHWPARAMS1 bits[2:0] and decides whether the vendor's GCTL block keeps
       * GBLHIBERNATIONEN.  mdwidth is GHWPARAMS0 bits[15:8] in bits -> bytes.
       * RAM1 transmit depth is GHWPARAMS7 bits[15:0]. */
      Log (
           "UKE-CORE: mode=%u en_pwropt=%u mdwidth_bits=%u ram1_depth=%u ram2_depth=%u",
           (UINTN)(Hw0 & 3U),
           (UINTN)(Hw1 & 7U),
           (UINTN)((Hw0 >> 8) & 0xFFU),
           (UINTN)(Hw7 & 0xFFFFU),
           (UINTN)((Hw7 >> 16) & 0xFFFFU)
           );
      Log ("UKE-CORE: gctl=%08x dcfg=%08x ghw0=%08x ghw1=%08x ghw7=%08x",
           Gctl, Dcfg, Hw0, Hw1, Hw7);
      Log (
           "UKE-FIFO: txfifo %08x %08x %08x %08x (0xc300..0xc30c)",
           MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GTXFIFOSIZ (0)),
           MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GTXFIFOSIZ (1)),
           MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GTXFIFOSIZ (2)),
           MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GTXFIFOSIZ (3))
           );
      Log (
           "UKE-RCG: cmd=%08x cfg=%08x m=%08x n=%08x d=%08x (usb30_prim_master_clk_src)",
           MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_RCG_CMD),
           MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_RCG_CFG),
           MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_RCG_M),
           MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_RCG_N),
           MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_RCG_D)
           );
    }

    if (PcdGet32 (PcdUkeUsbPhyDump) != 0) {
      UINT32  PhyWords[UKE_QUD_PHY_WORDS];
      UINT32  GenCfg;
      UINTN   Line;
      UINTN   Word;

      //
      // Everything below is a read.  The whole point is to find out, without a
      // photograph and without the kernel running, in what state the vendor stack
      // left the two PHYs and the QSCRATCH clock routing.
      //
      for (Word = 0; Word < UKE_QUD_PHY_WORDS; Word++) {
        PhyWords[Word] = MmioRead32 (UKE_QUD_PHY_BASE + 4U * (UINT32)Word);
      }

      Log (
           "UKE-PHYD: eusb2 088e3000 window, %u words, 8 per line",
           (UINTN)UKE_QUD_PHY_WORDS
           );
      for (Line = 0; Line < UKE_QUD_PHY_HEAD_WORDS; Line += 8) {
        Log (
             "UKE-PHYD: %03x %08x %08x %08x %08x %08x %08x %08x %08x",
             (UINTN)(4U * (UINT32)Line),
             PhyWords[Line + 0],
             PhyWords[Line + 1],
             PhyWords[Line + 2],
             PhyWords[Line + 3],
             PhyWords[Line + 4],
             PhyWords[Line + 5],
             PhyWords[Line + 6],
             PhyWords[Line + 7]
             );
      }

      Log (
           "UKE-PHYD: %03x %08x %08x %08x %08x %08x (tail, ends at 0x150)",
           (UINTN)(4U * UKE_QUD_PHY_HEAD_WORDS),
           PhyWords[UKE_QUD_PHY_HEAD_WORDS + 0],
           PhyWords[UKE_QUD_PHY_HEAD_WORDS + 1],
           PhyWords[UKE_QUD_PHY_HEAD_WORDS + 2],
           PhyWords[UKE_QUD_PHY_HEAD_WORDS + 3],
           PhyWords[UKE_QUD_PHY_HEAD_WORDS + 4]
           );

      GenCfg = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_QSCRATCH_GENERAL_CFG);
      Log (
           "UKE-QSCFG: general_cfg=%08x utmi_clk_sel=%u phystatus_sw=%u utmi_clk_dis=%u (sel=1 would mean UTMI is the PIPE clock source)",
           GenCfg,
           (UINTN)((GenCfg & UKE_QUD_QSCRATCH_UTMI_CLK_SEL) ? 1 : 0),
           (UINTN)((GenCfg & UKE_QUD_QSCRATCH_PHYSTATUS_SW) ? 1 : 0),
           (UINTN)((GenCfg & UKE_QUD_QSCRATCH_UTMI_CLK_DIS) ? 1 : 0)
           );

      {
        UINT32 PipeCbcr = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_CBCR_PIPE_CLK);

        Log (
             "UKE-PIPE: phy_pipe_clk cbcr=%08x enable=%u halted=%u",
             PipeCbcr,
             (UINTN)((PipeCbcr & UKE_QUD_CBCR_ENABLE) ? 1 : 0),
             (UINTN)((PipeCbcr & UKE_QUD_CBCR_CLK_OFF) ? 1 : 0)
             );
        Log (
             "UKE-PIPE: src pipe=%08x aux=%08x mock_utmi=%08x mock_utmi_post=%08x (raw source words)",
             MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_SRC_PIPE_CLK),
             MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_SRC_AUX_CLK),
             MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_SRC_MOCK_UTMI),
             MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_SRC_MOCK_UTMI_POST)
             );
      }

      for (Word = 0; Word < UKE_QUD_QMP_OFFSET_COUNT; Word++) {
        if (mQudQmpOffset[Word] == 0xFFFF) {
          Log ("UKE-QMP: [%u] absent in qcom,qmp-phy-reg-offset", (UINTN)Word);
          continue;
        }

        Log (
             "UKE-QMP: [%u] +%04x %08x",
             (UINTN)Word,
             (UINTN)mQudQmpOffset[Word],
             MmioRead32 (UKE_QUD_QMP_BASE + mQudQmpOffset[Word])
             );
      }
    }

    if (PcdGet32 (PcdUkeUsbSessionValid) != 0) {
      UINT32 After;

      if ((Qs & UKE_QUD_QSCRATCH_VBUS_MASK) == UKE_QUD_QSCRATCH_VBUS_MASK) {
        Log ("UKE-QS: session bits already set, nothing to write");
      } else {
        //
        // The one state-changing write in this driver, and it is the vendor's own:
        // dwc3-msm sets UTMI_OTG_VBUS_VALID and SW_SESSVLD_SEL on this wrapper to give
        // the device controller a session.  Logged before and after so a boot that dies
        // here still says which register it died on.
        //
        Log ("UKE-QS: requesting session valid: before=%08x want=%08x",
             Qs, Qs | UKE_QUD_QSCRATCH_VBUS_MASK);
        MmioWrite32 (
          UKE_QUD_DWC3_BASE + UKE_QUD_QSCRATCH_HS_PHY_CTRL,
          Qs | UKE_QUD_QSCRATCH_VBUS_MASK
          );
        After = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_QSCRATCH_HS_PHY_CTRL);
        Log ("UKE-QS: after=%08x applied=%u (the kernel's acquire_vbus then early-returns)",
             After,
             (UINTN)(((After & UKE_QUD_QSCRATCH_VBUS_MASK) ==
                      UKE_QUD_QSCRATCH_VBUS_MASK) ? 1 : 0)
             );
      }
    }
  }
}

/**
  Report, and optionally stop, the USB controller this firmware is about to hand
  to the kernel.

  Two questions are answered here, both of which used to need a device round to
  guess at:

    * did the vendor USB stack manage to power the GDSC, ungate the USB clocks,
      de-assert the reset and reach a live DWC3, i.e. is the state XNU's
      QcomUsbQualify accepts even present?
    * is the controller left running (DCTL.RUN_STOP set, DSTS.DEVCTRLHLT clear)?
      The qualifier refuses that state, and the firmware stack has no
      ExitBootServices hook of its own, so the halt has to happen here.

  Nothing outside the GCC window is read until the power domain and the three
  required USB branches are proven live.
**/
STATIC
VOID
UkeUsbInheritProbe (
  IN BOOLEAN  Halt
  )
{
  UINT32   Cbcr[UKE_QUD_CBCR_COUNT];
  UINT32   Bcr;
  UINT32   Gdscr;
  UINT32   CfgGdscr;
  UINT32   Gsnpsid;
  UINT32   Gctl;
  UINT32   PhyCfg;
  UINT32   Dcfg;
  UINT32   Dctl;
  UINT32   Dsts;
  UINTN    Index;
  UINTN    ClocksRunning;
  UINTN    Poll;
  BOOLEAN  Powered;

  for (Index = 0; Index < UKE_QUD_CBCR_COUNT; Index++) {
    Cbcr[Index] = MmioRead32 (UKE_QUD_GCC_BASE + mQudCbcrOffset[Index]);
  }

  Bcr      = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_BCR);
  Gdscr    = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_GDSCR);
  CfgGdscr = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_CFG_GDSCR);

  Log ("UKE-QUD: gcc bcr=%08x gdscr=%08x cfg_gdscr=%08x", Bcr, Gdscr, CfgGdscr);
  Log (
       "UKE-QUD: cbcr %08x %08x %08x %08x %08x",
       Cbcr[0], Cbcr[1], Cbcr[2], Cbcr[3], Cbcr[4]
       );

  Powered = (CfgGdscr & UKE_QUD_CFG_GDSCR_POWER_UP_COMPLETE) != 0;
  ClocksRunning = UkeUsbRunningClocks (Cbcr);

  if (!UkeUsbCoreReady (Bcr, CfgGdscr, Cbcr)) {
    Log (
         "UKE-QUD: NOT INHERITABLE pwr=%u rst_deasserted=%u clocks=%u/%u (DWC3 not touched)",
         (UINTN)(Powered ? 1 : 0),
         (UINTN)((Bcr & 1U) ? 0 : 1),
         ClocksRunning,
         (UINTN)UKE_QUD_CBCR_REQUIRED
         );

    return;
  }

  Gsnpsid = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GSNPSID);
  Gctl    = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GCTL);
  PhyCfg  = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_GUSB2PHYCFG);
  Dcfg    = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DCFG);
  Dctl    = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DCTL);
  Dsts    = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DSTS);

  Log ("UKE-QUD: dwc3 gsnpsid=%08x gctl=%08x phycfg=%08x", Gsnpsid, Gctl, PhyCfg);
  Log (
       "UKE-QUD: dwc3 dcfg=%08x dctl=%08x dsts=%08x run_stop=%u halted=%u",
       Dcfg,
       Dctl,
       Dsts,
       (UINTN)((Dctl & UKE_QUD_DCTL_RUN_STOP) ? 1 : 0),
       (UINTN)((Dsts & UKE_QUD_DSTS_DEVCTRLHLT) ? 1 : 0)
       );

  if (!Halt) {
    return;
  }

  if ((Dctl & UKE_QUD_DCTL_RUN_STOP) != 0) {
    MmioWrite32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DCTL, Dctl & ~UKE_QUD_DCTL_RUN_STOP);
  }

  Dsts = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DSTS);
  for (Poll = 0; (Poll < 200) && ((Dsts & UKE_QUD_DSTS_DEVCTRLHLT) == 0); Poll++) {
    gBS->Stall (1000);
    Dsts = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DSTS);
  }

  Dctl = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DCTL);
  Log (
       "UKE-QUD: halt %u ms dctl=%08x dsts=%08x halted=%u",
       Poll,
       Dctl,
       Dsts,
       (UINTN)(((Dctl & UKE_QUD_DCTL_RUN_STOP) == 0) &&
               ((Dsts & UKE_QUD_DSTS_DEVCTRLHLT) != 0) ? 1 : 0)
       );
}

/**
  ExitBootServices: repeat the halt with the CPU to ourselves. The vendor USB
  stack keeps its own timers until boot services end, so a RUN_STOP cleared at
  ReadyToBoot can be set again before the kernel starts.
**/
STATIC
VOID
EFIAPI
UkeUsbHaltOnExitBootServices (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  UINT32  Bcr;
  UINT32  CfgGdscr;
  UINT32  Cbcr[UKE_QUD_CBCR_REQUIRED];
  UINT32  Dctl;
  UINTN   Index;

  Bcr = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_BCR);
  CfgGdscr = MmioRead32 (UKE_QUD_GCC_BASE + UKE_QUD_GCC_CFG_GDSCR);
  for (Index = 0; Index < UKE_QUD_CBCR_REQUIRED; Index++) {
    Cbcr[Index] = MmioRead32 (UKE_QUD_GCC_BASE + mQudCbcrOffset[Index]);
  }

  if (!UkeUsbCoreReady (Bcr, CfgGdscr, Cbcr)) {
    return;
  }

  Dctl = MmioRead32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DCTL);
  if ((Dctl & UKE_QUD_DCTL_RUN_STOP) != 0) {
    MmioWrite32 (UKE_QUD_DWC3_BASE + UKE_QUD_DWC3_DCTL, Dctl & ~UKE_QUD_DCTL_RUN_STOP);
  }
}

/**
  Bridge to Gunyah's virtual watchdog (the same calls UkeBootMemoryDxe makes, which are the
  ones Android's gh_virt_wdt driver makes). The tablet resets about half a minute into a boot
  nobody pets, and this driver holds the CPU for the mass-storage window, so it pets too.
**/
STATIC
VOID
UkeWatchdogPet (
  OUT UINT64  *Status
  )
{
  register UINT64 X0 __asm ("x0") = 0x86000007;
  register UINT64 X1 __asm ("x1") = 0;
  register UINT64 X2 __asm ("x2") = 0;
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

  if (Status != NULL) {
    *Status = X0;
  }
}

STATIC
BOOLEAN
VolumeUpPressed (
  VOID
  );   /* defined below; the panel hold in DumpPreviousBootLog uses it */

STATIC
VOID
Log (
  IN CONST CHAR8  *Format,
  ...
  )
{
  VA_LIST  Args;
  UINTN    Printed;

  if (mLogLen + UKE_LOG_LINE_MAX + 2 > sizeof (mLog)) {
    return;
  }

  VA_START (Args, Format);
  Printed = AsciiVSPrint (&mLog[mLogLen], UKE_LOG_LINE_MAX, Format, Args);
  VA_END (Args);

  if ((Printed == 0) || (Printed >= UKE_LOG_LINE_MAX)) {
    return;
  }

  mLog[mLogLen + Printed]     = '\n';
  mLog[mLogLen + Printed + 1] = '\0';
  //
  // Printed through DebugLib, not ConOut: the panels this firmware actually reaches
  // (the dispatcher's "Loading driver at ..." lines, Sec's banner) all come from
  // DebugLib -> FrameBufferSerialPortLib, while the console route has produced nothing
  // on this board all along - including this driver's own "--- previous boot log ---"
  // echo. Same output path as the lines that do appear.
  //
  DEBUG ((DEBUG_WARN, "%a", &mLog[mLogLen]));
  mLogLen += Printed + 1;

  /* the buffer is NUL terminated after the newline, so this stays a C string */
  mLog[mLogLen] = '\0';
}

STATIC
EFI_STATUS
EFIAPI
LogDiskReset (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN BOOLEAN                 ExtendedVerification
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
LogDiskRead (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                  MediaId,
  IN EFI_LBA                 Lba,
  IN UINTN                   BufferSize,
  OUT VOID                  *Buffer
  )
{
  if ((BufferSize % UKE_LOG_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((Lba > mLogMedia.LastBlock) ||
      ((BufferSize / UKE_LOG_BLOCK_SIZE) > mLogMedia.LastBlock + 1 - Lba))
  {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (Buffer, &mLog[Lba * UKE_LOG_BLOCK_SIZE], BufferSize);
  return EFI_SUCCESS;
}

/**
  The host may write the log area; the UEFI side treats it as opaque scratch and
  never reparses it.
**/
STATIC
EFI_STATUS
EFIAPI
LogDiskWrite (
  IN EFI_BLOCK_IO_PROTOCOL  *This,
  IN UINT32                  MediaId,
  IN EFI_LBA                 Lba,
  IN UINTN                   BufferSize,
  IN VOID                   *Buffer
  )
{
  if ((BufferSize % UKE_LOG_BLOCK_SIZE) != 0) {
    return EFI_BAD_BUFFER_SIZE;
  }

  if ((Lba > mLogMedia.LastBlock) ||
      ((BufferSize / UKE_LOG_BLOCK_SIZE) > mLogMedia.LastBlock + 1 - Lba))
  {
    return EFI_INVALID_PARAMETER;
  }

  CopyMem (&mLog[Lba * UKE_LOG_BLOCK_SIZE], Buffer, BufferSize);
  mLogLen = 0;
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
EFIAPI
LogDiskFlush (
  IN EFI_BLOCK_IO_PROTOCOL  *This
  )
{
  return EFI_SUCCESS;
}

STATIC
EFI_STATUS
InstallLogDisk (
  VOID
  )
{
  EFI_HANDLE  Handle;

  mLogMedia.MediaId          = 1;
  mLogMedia.RemovableMedia   = FALSE;
  mLogMedia.MediaPresent     = TRUE;
  mLogMedia.LogicalPartition = FALSE;
  mLogMedia.ReadOnly         = FALSE;
  mLogMedia.WriteCaching     = FALSE;
  mLogMedia.BlockSize        = UKE_LOG_BLOCK_SIZE;
  mLogMedia.IoAlign          = 1;
  mLogMedia.LastBlock        = UKE_LOG_BLOCKS - 1;

  mLogBlockIo.Revision    = EFI_BLOCK_IO_PROTOCOL_REVISION;
  mLogBlockIo.Media       = &mLogMedia;
  mLogBlockIo.Reset       = LogDiskReset;
  mLogBlockIo.ReadBlocks  = LogDiskRead;
  mLogBlockIo.WriteBlocks = LogDiskWrite;
  mLogBlockIo.FlushBlocks = LogDiskFlush;

  mDevicePath.Vendor.Header.Type    = HARDWARE_DEVICE_PATH;
  mDevicePath.Vendor.Header.SubType = HW_VENDOR_DP;
  SetDevicePathNodeLength (&mDevicePath.Vendor, sizeof (VENDOR_DEVICE_PATH));
  CopyMem (&mDevicePath.Vendor.Guid, &mUkeLogDiskGuid, sizeof (EFI_GUID));
  mDevicePath.End.Type    = END_DEVICE_PATH_TYPE;
  mDevicePath.End.SubType = END_ENTIRE_DEVICE_PATH_SUBTYPE;
  SetDevicePathNodeLength (&mDevicePath.End, sizeof (EFI_DEVICE_PATH_PROTOCOL));

  Handle = NULL;
  return gBS->InstallMultipleProtocolInterfaces (
                &Handle,
                &gEfiDevicePathProtocolGuid,
                &mDevicePath,
                &gEfiBlockIoProtocolGuid,
                &mLogBlockIo,
                NULL
                );
}

/**
  Name a block device from the vendor GUID in its device path, so a photo of the
  panel says which UFS LUN came up instead of "block device 3".
**/
STATIC
CONST CHAR8 *
BlockIoName (
  IN EFI_HANDLE  Handle
  )
{
  EFI_DEVICE_PATH_PROTOCOL  *Path;
  EFI_DEVICE_PATH_PROTOCOL  *Node;
  UINTN                      Index;

  if (EFI_ERROR (gBS->HandleProtocol (Handle, &gEfiDevicePathProtocolGuid, (VOID **)&Path))) {
    return "block";
  }

  for (Node = Path; !IsDevicePathEnd (Node); Node = NextDevicePathNode (Node)) {
    if ((DevicePathType (Node) == HARDWARE_DEVICE_PATH) && (DevicePathSubType (Node) == HW_VENDOR_DP)) {
      VENDOR_DEVICE_PATH  *Vendor = (VENDOR_DEVICE_PATH *)Node;

      if (CompareGuid (&Vendor->Guid, &mUkeLogDiskGuid)) {
        return "UKE-LOG";
      }

      for (Index = 0; Index < UKE_LOG_MAX_LUNS; Index++) {
        if (CompareGuid (&Vendor->Guid, &mUfsLuGuid[Index])) {
          return mUfsLuName[Index];
        }
      }
    }
  }

  return "block";
}

/**
  Append bytes to the log media without mirroring them to the console: a pram
  dump is far too long for the panel, but the host reads the whole disk.
**/
STATIC
VOID
LogAppendRaw (
  IN CONST CHAR8  *Text,
  IN UINTN         Length
  )
{
  UINTN  Room;

  if (Length == 0) {
    return;
  }

  Room = sizeof (mLog) - mLogLen - 1;
  if (Length > Room) {
    Length = Room;
  }

  CopyMem (&mLog[mLogLen], Text, Length);
  mLogLen += Length;
  mLog[mLogLen] = '\0';
}


/**
  Page through the previous boot's text on the panel.

  The two-window echo above shows the first lines and the last lines, which is all that fits
  in one photograph. The rest of the kernel log was only reachable over USB - and that needs
  the vendor function stack, which does not survive on this board. So the same text is offered
  one page at a time: Volume Up prints the next page, Volume Down (or the timeout) continues
  the boot. A camera then captures the whole log, not a window of it.
**/
STATIC
UINTN
PanelPrintPage (
  IN UINTN  StartLine,
  IN UINTN  Lines
  )
{
  UINTN  Line;
  UINTN  Offset;
  UINTN  Printed;

  Offset  = 0;
  Line    = 0;
  Printed = 0;
  while ((Offset < mLogLen) && (Line < StartLine)) {
    if (mLog[Offset] == '\n') {
      Line++;
    }

    Offset++;
  }

  while ((Offset < mLogLen) && (Printed < Lines)) {
    DEBUG ((DEBUG_WARN, "%a", &mLog[Offset]));
    while ((Offset < mLogLen) && (mLog[Offset] != '\n')) {
      Offset++;
    }

    if (Offset < mLogLen) {
      Offset++;
    }

    Printed++;
  }

  return Printed;
}

STATIC
VOID
DumpPagedLog (
  IN UINT32  HoldSeconds
  )
{
  UINTN    StartLine;
  UINTN    Page;
  UINTN    Lines;
  UINT32   Remaining;
  BOOLEAN  NextPage;

  StartLine = 0;
  Page      = 1;
  for (;;) {
    DEBUG ((DEBUG_WARN, "--- boot log page %u (vol-up next, vol-down continue) ---\n", Page));
    Lines = PanelPrintPage (StartLine, 22);
    StartLine += Lines;
    if (Lines < 22) {
      return;
    }

    gBS->Stall (200 * 1000);

    NextPage  = FALSE;
    Remaining = (HoldSeconds == 0) ? 20 : HoldSeconds;
    while (Remaining > 0) {
      EFI_INPUT_KEY  Key;

      UkeWatchdogPet (NULL);
      if ((gST->ConIn != NULL) && (gST->ConIn->ReadKeyStroke != NULL)) {
        while (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
          if (Key.ScanCode == SCAN_DOWN) {
            return;
          }

          if (Key.ScanCode == SCAN_UP) {
            NextPage = TRUE;
          }
        }
      }

      if (NextPage) {
        break;
      }

      gBS->Stall (20 * 1000);
      Remaining--;
    }

    if (!NextPage) {
      return;
    }

    Page++;
  }
}


/**
  Print a printable run out of one 64-byte slot in the pram window.

  The kernel-side probe leaves its breadcrumbs in the pram window (uke_usb writes
  UKEUSB-STARTUP-ENTERED and UKEUSB-STEP-nnn at +0x1000, UkeLastLog uses +0x1100), and the whole
  window scan above only reports them if they happen to survive as a long enough run. Reading the
  slot directly turns "did a kernel STARTUP from that archive run at all" into one line on the
  panel, with no thresholds in the way.
**/
STATIC
VOID
LogPramSlot (
  IN CONST UINT8  *Pram,
  IN UINTN         Size,
  IN UINTN         Offset
  )
{
  CHAR8  Text[49];
  UINTN  Index;
  UINTN  Copied;

  if (Offset + 64 > Size) {
    return;
  }

  Copied = 0;
  for (Index = 0; (Index < 48) && (Pram[Offset + Index] >= 0x20) && (Pram[Offset + Index] < 0x7f); Index++) {
    Text[Copied++] = (CHAR8)Pram[Offset + Index];
  }

  Text[Copied] = '\0';
  if (Copied == 0) {
    Log ("pram slot 0x%lx: <no printable text>", Offset);
  } else {
    Log ("pram slot 0x%lx: \"%a\"", Offset, Text);
  }
}


/**
  Raw hex of one 64-byte slot: if the kernel wrote something that is not printable text (a partial
  record, a differently aligned write), hex is the only way to see it at all.
**/
STATIC
VOID
LogPramSlotRaw (
  IN CONST UINT8  *Pram,
  IN UINTN         Size,
  IN UINTN         Offset
  )
{
  if (Offset + 16 > Size) {
    return;
  }

  Log (
       "pram slot 0x%lx raw: %02x %02x %02x %02x %02x %02x %02x %02x  %02x %02x %02x %02x %02x %02x %02x %02x",
       Offset,
       Pram[Offset], Pram[Offset + 1], Pram[Offset + 2], Pram[Offset + 3],
       Pram[Offset + 4], Pram[Offset + 5], Pram[Offset + 6], Pram[Offset + 7],
       Pram[Offset + 8], Pram[Offset + 9], Pram[Offset + 10], Pram[Offset + 11],
       Pram[Offset + 12], Pram[Offset + 13], Pram[Offset + 14], Pram[Offset + 15]
       );
}

/**
  Find a literal marker anywhere in the window.

  The kernel is expected to write UKEUSB-* at +0x1000, but an offset that is off by a page, a
  mapping that landed elsewhere or a record written by a different path all render the fixed slots
  useless. Searching the whole window for the marker itself removes that assumption: every hit is
  reported with its offset and the text that follows.
**/
STATIC
VOID
LogPramFind (
  IN CONST UINT8  *Pram,
  IN UINTN         Size,
  IN CONST CHAR8  *Marker
  )
{
  UINTN  Length;
  UINTN  Offset;
  UINTN  Found;
  UINTN  Index;
  UINTN  Copied;
  CHAR8  Text[41];

  Length = AsciiStrLen (Marker);
  Found  = 0;
  for (Offset = 0; (Offset + Length <= Size) && (Found < 4); Offset++) {
    if (CompareMem (&Pram[Offset], Marker, Length) != 0) {
      continue;
    }

    Copied = 0;
    for (Index = 0; (Index < 40) && ((Offset + Index) < Size); Index++) {
      UINT8  Byte = Pram[Offset + Index];
      if ((Byte < 0x20) || (Byte >= 0x7f)) {
        break;
      }
      Text[Copied++] = (CHAR8)Byte;
    }
    Text[Copied] = '\0';
    Log ("pram find \"%a\" at 0x%lx: \"%a\"", Marker, Offset, Text);
    Found++;
  }

  if (Found == 0) {
    Log ("pram find \"%a\": not present in %u KiB", Marker, (UINTN)(Size / 1024));
  }
}

/**
  Dump the log the *previous* boot's kernel left in its own pram window.

  This is the channel that replaces photographing the panel. The kernel's
  package/UkeLastLog.c copies the newest msgbuf bytes into two 128 KiB slots at
  0x9FFE00000 + 0x1C0000 every 500 ms, unconditionally - no boot argument, no
  UFS, no USB - each slot a UKE_LOG_RECORD_HEADER followed by the text, with
  Commit written only after the copy finished. The firmware's own
  DumpPreviousBootLog() above scans a *different* window (PcdUkePramBase,
  0xFF800000), which is why every earlier export reported "no printable text":
  the kernel never writes that address.

  Read-only. Both slots are checked and the newest committed one is printed, so a
  reset in the middle of a copy costs one snapshot instead of the whole log.

  @param[in]  Prefix  log line prefix, e.g. "UKELOG1".
**/
STATIC
VOID
DumpKernelLog (
  IN CONST CHAR8  *Prefix
  )
{
  EFI_STATUS                  Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  UKE_LOG_RECORD_HEADER       *Header;
  UKE_LOG_RECORD_HEADER       *Best;
  CONST UINT8                 *Text;
  UINTN                       Slot;
  UINTN                       Offset;
  UINTN                       Length;
  UINTN                       Line;
  CHAR8                       Chunk[81];

  Status = gDS->GetMemorySpaceDescriptor (UKE_PRAM_WINDOW_BASE, &Descriptor);
  if (EFI_ERROR (Status)) {
    Log ("%a: window 0x%lx not described %r", Prefix, UKE_PRAM_WINDOW_BASE, Status);
    return;
  }

  Best = NULL;
  for (Slot = 0; Slot < UKE_LOG_SLOTS; Slot++) {
    Header = (UKE_LOG_RECORD_HEADER *)(UINTN)(
      UKE_PRAM_WINDOW_BASE + UKE_LOG_ARENA_OFFSET + Slot * UKE_LOG_SLOT_BYTES);
    if ((Header->Magic != UKE_LOG_MAGIC) || (Header->Commit != UKE_LOG_COMMIT)) {
      Log ("%a: slot %u empty magic=%08x commit=%08x", Prefix, (UINTN)Slot,
           Header->Magic, Header->Commit);
      continue;
    }

    if (Header->Length > UKE_LOG_TEXT_CAPACITY) {
      Log ("%a: slot %u length %u exceeds capacity", Prefix, (UINTN)Slot, Header->Length);
      continue;
    }

    Log ("%a: slot %u seq=%u len=%u flags=%08x", Prefix, (UINTN)Slot,
         Header->Sequence, Header->Length, Header->Flags);
    if ((Best == NULL) || (Header->Sequence > Best->Sequence)) {
      Best = Header;
    }
  }

  if (Best == NULL) {
    Log ("%a: no committed kernel snapshot in 0x%lx+0x%lx", Prefix,
         UKE_PRAM_WINDOW_BASE, UKE_LOG_ARENA_OFFSET);
    return;
  }

  //
  // The newest bytes, not the oldest: a boot that stopped is described by the end
  // of the buffer, and the slots hold a whole msgbuf tail (128 KiB) that no log
  // export can carry.
  //
  Length = Best->Length;
  if (Length > 3072) {
    Text   = (CONST UINT8 *)Best + sizeof (*Best) + (Length - 3072);
    Length = 3072;
  } else {
    Text = (CONST UINT8 *)Best + sizeof (*Best);
  }

  Log ("%a: text %u bytes (tail), seq=%u", Prefix, (UINTN)Length, Best->Sequence);
  Line = 0;
  for (Offset = 0; Offset < Length; Offset++) {
    UINT8 Byte = Text[Offset];

    if ((Byte == '\r') || (Byte == '\n')) {
      if (Line != 0) {
        Chunk[Line] = '\0';
        Log ("%a| %a", Prefix, Chunk);
        Line = 0;
      }

      continue;
    }

    Chunk[Line++] = (Byte >= 0x20 && Byte < 0x7f) ? (CHAR8)Byte : '.';
    if (Line == 80) {
      Chunk[Line] = '\0';
      Log ("%a| %a", Prefix, Chunk);
      Line = 0;
    }
  }

  if (Line != 0) {
    Chunk[Line] = '\0';
    Log ("%a| %a", Prefix, Chunk);
  }
}

/**
  Copy the previous boot's kernel log out of the pram window.

  XNU keeps its embedded panic record (and, with the sheng log writer, a msgbuf
  snapshot) in the reserved /chosen/pram region, which nothing rewrites across a
  reset, so the next UEFI run can lift it into the log disk.  That is what makes
  a kernel log readable over USB: the kernel needs no storage driver for it.

  Only printable runs are kept (joined by newlines); the region is otherwise raw
  DRAM, and when DRAM did not survive the reset the summary line says so.
**/
STATIC
VOID
DumpPreviousBootLog (
  VOID
  )
{
  EFI_STATUS                  Status;
  EFI_GCD_MEMORY_SPACE_DESCRIPTOR  Descriptor;
  UINT64                      Base;
  UINT64                      Size;
  CONST UINT8                *Pram;
  UINTN                       Index;
  UINTN                       RunStart;
  UINTN                       Printable;
  UINTN                       TextBytes;
  CHAR8                       Sample[49];
  UINTN                       PanelTail[UKE_PANEL_LINES];
  UINTN                       PanelHead[UKE_PANEL_HEAD_LINES];
  UINTN                       PanelHeadCount;
  UINTN                       PanelTailAt;
  UINTN                       PanelTailCount;

  Base = PcdGet64 (PcdUkePramBase);
  Size = PcdGet64 (PcdUkePramSize);
  if ((Base == 0) || (Size < EFI_PAGE_SIZE)) {
    Log ("pram: not configured");
    return;
  }

  //
  // Only touch the window when the DXE core knows it: an unmapped read here
  // would fault before anything is served to the host.
  //
  Status = gDS->GetMemorySpaceDescriptor (Base, &Descriptor);
  if (EFI_ERROR (Status)) {
    Log ("pram: 0x%lx not described %r", Base, Status);
    return;
  }

  Pram          = (CONST UINT8 *)(UINTN)Base;
  Printable     = 0;
  TextBytes     = 0;
  RunStart      = 0;
  PanelTailAt    = 0;
  PanelTailCount = 0;
  PanelHeadCount = 0;
  Sample[0]     = '\0';

  Log ("--- pram 0x%lx (%u KiB) from the previous boot ---", Base, Size / 1024);
  Log ("pram head: %02x %02x %02x %02x %02x %02x %02x %02x  %02x %02x %02x %02x %02x %02x %02x %02x",
      Pram[0], Pram[1], Pram[2], Pram[3], Pram[4], Pram[5], Pram[6], Pram[7],
      Pram[8], Pram[9], Pram[10], Pram[11], Pram[12], Pram[13], Pram[14], Pram[15]);
  //
  // The kernel's own breadcrumbs, read straight out of their slots: UKEUSB at +0x1000 and
  // UkeLastLog at +0x1100. One line each, no scan thresholds involved.
  //
  LogPramSlot (Pram, (UINTN)Size, 0x1000);
  LogPramSlot (Pram, (UINTN)Size, 0x1100);
  LogPramSlot (Pram, (UINTN)Size, 0x1200);
  LogPramSlotRaw (Pram, (UINTN)Size, 0x1000);
  LogPramSlotRaw (Pram, (UINTN)Size, 0x1200);
  LogPramFind (Pram, (UINTN)Size, "UKEUSB");
  LogPramFind (Pram, (UINTN)Size, "UKELASTLOG");
  /*
    QcomXnuUsbDebug's own records (STATE 79). The window's first 0x37F000 bytes
    are XNU's msgbuf ring, so the component writes to the last page instead:
    +0x37F000 carries QCOMUSB PHASE=/ERR=/TR=/P=/LAST= for the last phase it
    reached, +0x37F100 the last control request it was asked for. Reading them
    here is what turns "the gadget attached and then stalled" into a named phase
    and request without any console.
  */
  LogPramSlot (Pram, (UINTN)Size, 0x37F000);
  LogPramSlot (Pram, (UINTN)Size, 0x37F100);
  /*
    Hex as well as text, four lines per slot: a record that is present but has a
    clobbered prefix, or one that arrived with different alignment, reads as "no
    printable text" and leaves nothing to act on. 64 bytes covers the whole
    record, so the next reading cannot be ambiguous.
  */
  for (UINTN Offset = 0x37F000; Offset <= 0x37F040; Offset += 16) {
    LogPramSlotRaw (Pram, (UINTN)Size, Offset);
  }
  for (UINTN Offset = 0x37F100; Offset <= 0x37F140; Offset += 16) {
    LogPramSlotRaw (Pram, (UINTN)Size, Offset);
  }
  LogPramFind (Pram, (UINTN)Size, "QCOMUSB");

  for (Index = 0; Index <= Size; Index++) {
    BOOLEAN  Keep;

    Keep = (Index < Size) &&
           (((Pram[Index] >= 0x20) && (Pram[Index] < 0x7f)) ||
            (Pram[Index] == '\t') || (Pram[Index] == '\r'));

    if (Keep) {
      if (Printable == 0) {
        RunStart = Index;
      }

      Printable++;
      continue;
    }

    //
    // End of a run: keep it when it looks like text rather than a stray byte.
    //
    if (Printable >= 8) {
      if ((Sample[0] == '\0') && (Printable >= 16)) {
        UINTN  Copy = Printable;

        if (Copy > sizeof (Sample) - 1) {
          Copy = sizeof (Sample) - 1;
        }

        CopyMem (Sample, &Pram[RunStart], Copy);
        Sample[Copy] = '\0';
      }

      if (TextBytes + Printable + 2 < UKE_PRAM_TEXT_MAX) {
        if (PanelHeadCount < UKE_PANEL_HEAD_LINES) {
          PanelHead[PanelHeadCount++] = mLogLen;
        }
        PanelTail[PanelTailAt] = mLogLen;
        PanelTailAt = (PanelTailAt + 1) % UKE_PANEL_LINES;
        if (PanelTailCount < UKE_PANEL_LINES) {
          PanelTailCount++;
        }

        LogAppendRaw ((CONST CHAR8 *)&Pram[RunStart], Printable);
        LogAppendRaw ("\n", 1);
        TextBytes += Printable + 1;
      }
    }

    Printable = 0;
  }

  Log ("--- pram end: %u KiB of text kept in %u lines ---", TextBytes / 1024, PanelTailCount);
  if (Sample[0] != '\0') {
    Log ("pram first text: \"%a\"", Sample);
  } else {
    Log ("pram first text: <none: DRAM did not survive, or the kernel never wrote>");
  }

  //
  // Fallback for a host that cannot reach the USB LUN: echo the newest lines onto the panel while the
  // mass-storage window holds the screen still. About 34 lines fit in a photograph of this display, so
  // even with no USB at all the tail of the previous boot's kernel log is readable.
  //
  if (PanelTailCount > 0) {
    UINTN  Line;
    UINTN  First;

    //
    // Two windows, not one: the earliest lines are where the early-boot probes print (UkeUsbLogDxe
    // itself, uke_usb's DWC3 identity, ArmCpu) and the newest are where a panic lands. A single tail
    // window showed only the panic and lost the probes entirely.
    //
    DEBUG ((DEBUG_WARN, "--- previous boot log: first %u lines ---\n", PanelHeadCount));
    for (Line = 0; Line < PanelHeadCount; Line++) {
      DEBUG ((DEBUG_WARN, "%a\n", &mLog[PanelHead[Line]]));
    }
    if (PanelTailCount > PanelHeadCount) {
      First = (PanelTailAt + UKE_PANEL_LINES - PanelTailCount) % UKE_PANEL_LINES;
      DEBUG ((DEBUG_WARN, "--- and the last %u ---\n", PanelTailCount - PanelHeadCount));
      for (Line = PanelHeadCount; Line < PanelTailCount; Line++) {
        DEBUG ((DEBUG_WARN, "%a\n", &mLog[PanelTail[(First + Line) % UKE_PANEL_LINES]]));
      }
    }
  }

  //
  // Hold the screen whether or not anything was kept: ReadyToBoot is followed immediately by the
  // loader's own output, and "pram was empty" is itself an answer that has to be photographed.
  //
  {
    UINT32  HoldSeconds = PcdGet32 (PcdUkePanelHoldSeconds);
    while (HoldSeconds > 0) {
      if (VolumeUpPressed ()) {
        break;
      }
      // Gunyah's virtual watchdog resets a boot nobody pets about half a minute in, and both
      // panel windows stall the CPU for the camera, so pet here as well.
      UkeWatchdogPet (NULL);
      gBS->Stall (20 * 1000);
      HoldSeconds--;
    }

    if (PcdGet32 (PcdUkePageHoldSeconds) != 0) {
      DumpPagedLog (PcdGet32 (PcdUkePageHoldSeconds));
    }
  }
}

STATIC
BOOLEAN
VolumeUpPressed (
  VOID
  )
{
  EFI_INPUT_KEY  Key;

  if ((gST->ConIn == NULL) || (gST->ConIn->ReadKeyStroke == NULL)) {
    return FALSE;
  }

  while (!EFI_ERROR (gST->ConIn->ReadKeyStroke (gST->ConIn, &Key))) {
    if (Key.ScanCode == SCAN_UP) {
      return TRUE;
    }
  }

  return FALSE;
}

/**
  ReadyToBoot: by now BDS has dispatched every driver it could (it walks the
  remaining queue through gDS->Dispatch while connecting controllers), so this is
  the first moment the USB MSD and the UFS LUNs are both present.
**/
STATIC
VOID
EFIAPI
UkeUsbLogReadyToBoot (
  IN EFI_EVENT  Event,
  IN VOID       *Context
  )
{
  EFI_STATUS               Status;
  UKE_USB_MSD_PROTOCOL     *Msd;
  VOID                     *UsbFn;
  EFI_HANDLE               *Handles;
  UINTN                     HandleCount;
  UINTN                     Index;
  UINT8                     MaxLun;
  UINT8                     Assigned;
  UINT32                    HoldSeconds;
  EFI_BLOCK_IO_PROTOCOL    *Candidates[UKE_LOG_MAX_LUNS];
  UINTN                     CandidateCount;

  Handles        = NULL;
  HandleCount    = 0;
  MaxLun         = 0;
  Assigned       = 0;
  CandidateCount = 0;
  HoldSeconds    = PcdGet32 (PcdUkeUsbLogHoldSeconds);

  Log ("UKE-LOG: ready-to-boot hold=%u", HoldSeconds);
  UkePersistStage (UKE_STAGE_LOG_READY_TO_BOOT, HoldSeconds);
  DumpPreviousBootLog ();
  DumpKernelLog ("UKELOG1");

  //
  // Before boot services end, answer the inheritance questions the kernel's USB
  // module asks: is the power domain on, are the USB clocks running, and is the
  // controller halted rather than left running by the vendor stack?  The panel
  // gets its own window so these lines are not scrolled away by the loader.
  //
  if (PcdGet32 (PcdUkeUsbHandoff) != 0) {
    UINT32  ProbeHold = PcdGet32 (PcdUkeUsbProbeHoldSeconds);

    //
    // Create the hand-off state the kernel's USB module requires, then report it.
    // Until this existed the GDSC was never powered on this board, so the DWC3
    // ignored every register the kernel wrote and the CDC-ACM console could not
    // answer a single control transfer.
    //
    if (PcdGet32 (PcdUkeUsbSnapshot) != 0) {
      UkeUsbSnapshot ();
    }

    UkePersistStage (UKE_STAGE_LOG_PROBED, 0);
    UkeUsbInheritProbe (TRUE);
    while (ProbeHold > 0) {
      if (VolumeUpPressed ()) {
        break;
      }

      UkeWatchdogPet (NULL);
      gBS->Stall (20 * 1000);
      ProbeHold--;
    }
  }

  UkeRamoopsPublish ();

  Status = gBS->LocateProtocol (&mUsbMsdProtocolGuid, NULL, (VOID **)&Msd);
  Log ("UKE-LOG: usb-msd %r", Status);
  if (EFI_ERROR (Status)) {
    return;
  }

  Status = gBS->LocateProtocol (&mUsbfnIoProtocolGuid, NULL, (VOID **)&UsbFn);
  Log ("UKE-LOG: usbfn-io %r", Status);

  Status = Msd->QueryMaxLun (Msd, &MaxLun);
  Log ("UKE-LOG: max-lun=%u %r", MaxLun, Status);
  if (EFI_ERROR (Status) || (MaxLun == 0)) {
    return;
  }

  //
  // The RAM log disk always goes first so it is LUN 0 on the host.
  //
  Candidates[CandidateCount++] = &mLogBlockIo;

  Status = gBS->LocateHandleBuffer (
                  ByProtocol,
                  &gEfiBlockIoProtocolGuid,
                  NULL,
                  &HandleCount,
                  &Handles
                  );
  if (EFI_ERROR (Status)) {
    Log ("UKE-LOG: no block io %r", Status);
    return;
  }

  for (Index = 0; (Index < HandleCount) && (CandidateCount < UKE_LOG_MAX_LUNS); Index++) {
    EFI_BLOCK_IO_PROTOCOL  *BlockIo;

    if (EFI_ERROR (gBS->HandleProtocol (Handles[Index], &gEfiBlockIoProtocolGuid, (VOID **)&BlockIo))) {
      continue;
    }

    if ((BlockIo->Media == NULL) || !BlockIo->Media->MediaPresent || (BlockIo == &mLogBlockIo)) {
      continue;
    }

    Log (
         "UKE-LOG: blk %a %uMB w=%u",
         BlockIoName (Handles[Index]),
         (UINTN)((BlockIo->Media->LastBlock + 1) * BlockIo->Media->BlockSize / (1024 * 1024)),
         (UINTN)(BlockIo->Media->ReadOnly ? 0 : 1)
         );

    Candidates[CandidateCount++] = BlockIo;
  }

  Log ("UKE-LOG: %u candidates of %u handles", CandidateCount, HandleCount);
  gBS->FreePool (Handles);

  for (Index = 0; (Index < CandidateCount) && (Assigned < MaxLun); Index++) {
    Status = Msd->AssignBlkIoHandle (Msd, Candidates[Index], Assigned);
    if (EFI_ERROR (Status)) {
      Log ("UKE-LOG: assign lun%u %r", (UINTN)Assigned, Status);
      continue;
    }

    Assigned++;
  }

  Log ("UKE-LOG: assigned %u luns", (UINTN)Assigned);
  if (Assigned == 0) {
    return;
  }

  Status = Msd->StartDevice (Msd);
  Log ("UKE-LOG: start %r", Status);
  if (EFI_ERROR (Status)) {
    return;
  }

  gBS->SetWatchdogTimer (0, 0, 0, NULL);
  Log ("UKE-LOG: usb up, vol-up ends");

  {
    UINT64  WatchdogStatus;
    UkeWatchdogPet (&WatchdogStatus);
    Log ("UKE-LOG: gunyah pet %lx", WatchdogStatus);
  }

  while (HoldSeconds > 0) {
    (VOID)Msd->EventHandler (Msd);
    if (VolumeUpPressed ()) {
      Log ("UKE-LOG: volume-up");
      break;
    }

    UkeWatchdogPet (NULL);
    gBS->Stall (20 * 1000);
    if ((HoldSeconds % 5) == 0) {
      Log ("UKE-LOG: t=%u", HoldSeconds);
    }

    HoldSeconds--;
  }

  Status = Msd->StopDevice (Msd);
  Log ("UKE-LOG: stop %r, booting on", Status);
}

EFI_STATUS
EFIAPI
UkeUsbLogDxeEntry (
  IN EFI_HANDLE        ImageHandle,
  IN EFI_SYSTEM_TABLE  *SystemTable
  )
{
  EFI_STATUS  Status;
  EFI_EVENT   Event;

  ZeroMem (mLog, sizeof (mLog));
  mLogLen = 0;

  //
  // First line of the disk: if the firmware dies before ReadyToBoot this is the only
  // evidence that this driver's entry point ran at all.
  //
  Log ("UKE-LOG: driver entry");
  UkePersistStage (UKE_STAGE_LOG_ENTRY, 0);

  Status = InstallLogDisk ();
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UKE-LOG: cannot publish the log disk: %r\n", Status));
  }

  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  UkeUsbLogReadyToBoot,
                  NULL,
                  &gEfiEventReadyToBootGuid,
                  &Event
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UKE-LOG: cannot arm ReadyToBoot: %r\n", Status));
    return Status;
  }

  //
  // The vendor USB stack keeps running its own timers until boot services end and
  // has no ExitBootServices hook, so the halt is repeated here, with the image
  // about to be handed over: this is the last write that can set the controller
  // state the kernel expects to inherit.
  //
  Status = gBS->CreateEventEx (
                  EVT_NOTIFY_SIGNAL,
                  TPL_CALLBACK,
                  UkeUsbHaltOnExitBootServices,
                  NULL,
                  &gEfiEventExitBootServicesGuid,
                  &Event
                  );
  if (EFI_ERROR (Status)) {
    DEBUG ((DEBUG_ERROR, "UKE-LOG: cannot arm ExitBootServices: %r\n", Status));
  }

  return EFI_SUCCESS;
}
