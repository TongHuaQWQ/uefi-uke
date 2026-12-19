##
#
#  Copyright (c) 2011 - 2022, ARM Limited. All rights reserved.
#  Copyright (c) 2014, Linaro Limited. All rights reserved.
#  Copyright (c) 2015 - 2020, Intel Corporation. All rights reserved.
#  Copyright (c) 2018, Bingxing Wang. All rights reserved.
#  Copyright (c) Microsoft Corporation.
#
#  SPDX-License-Identifier: BSD-2-Clause-Patent
#
##

################################################################################
#
# Defines Section - statements that will be processed to create a Makefile.
#
################################################################################
[Defines]
  PLATFORM_NAME                  = uke
  PLATFORM_GUID                  = 7E3A5B2C-4D6F-4A8B-9C1D-2E3F4A5B6C7D
  PLATFORM_VERSION               = 0.1
  DSC_SPECIFICATION              = 0x00010005
  OUTPUT_DIRECTORY               = Build/ukePkg
  SUPPORTED_ARCHITECTURES        = AARCH64
  BUILD_TARGETS                  = RELEASE|DEBUG
  SKUID_IDENTIFIER               = DEFAULT
  FLASH_DEFINITION               = ukePkg/uke.fdf
  USE_CUSTOM_DISPLAY_DRIVER      = 0
  #
  # Vendor hardware switches; all three gate blocks in Include/DXE.inc and
  # Include/APRIORI.inc.
  #
  #   UKE_VENDOR_HW      = 1  -> the whole stock fleet, minus storage below
  #   UKE_VENDOR_USB     = 1  -> only the clock/power/PMIC base plus the USB
  #                              function stack (UsbfnDwc3Dxe, UsbPwrCtrlDxe,
  #                              UsbDeviceDxe, UsbConfigDxe, UsbInitDxe).  This
  #                              is the state XNU's QcomUsbQualify expects to
  #                              inherit: powered GDSC, ungated USB clocks,
  #                              de-asserted reset, DEVICE-role DWC3.  The
  #                              charger fleet stays out because
  #                              QcomChargerDxeLA arms a hardware watchdog
  #                              (logfs: "ChargerPlatform_Init Enabled WDOG.")
  #                              that nothing pets in this image.
  #   UKE_VENDOR_STORAGE = 0  -> no UFS/SD probing (needs UKE_VENDOR_HW)
  #
  UKE_VENDOR_HW                  = 0
  # ClockDxe is the only driver in the vendor set that carries gcc_usb30_prim_gdsc, the five
  # USB30/USB3-PRIM branch clocks and their BCRs -- i.e. the only thing that can actually power
  # the block. It was taken out after b75 (last dispatcher line, then a black screen), and with
  # UKE_VENDOR_USB=1 alone the fleet boots without it and leaves the DWC3 unpowered, which is
  # what the kernel sees as CSftRst never self-clearing. This switch puts it back on its own, so
  # one round answers "does ClockDxe work now that CmdDb/PwrUtils/Npa/Rpmh/Vcs/Pmic are all
  # present" without also dragging in the driver that used to kill this boot.
  UKE_VENDOR_CLOCK               = 0
  # Measured on hardware, the vendor chain does not survive this board: GlinkDxe and then
  # Smp2pDxe died inside their entries, ClockDxe stops the boot (black screen, no reset) and
  # without ClockDxe the SPMI driver takes a synchronous external abort on 0xC7E5008 (an SPMI
  # channel address: DFSC 0x10, the bus rejected it, i.e. the controller is unclocked).
  # The USB state that matters is read out instead, by UkeProgressDxe before the fleet and by
  # UkeUsbLogDxe at ReadyToBoot, and the kernel side owns the controller.
  UKE_VENDOR_USB                 = 0
  UKE_VENDOR_STORAGE             = 0
  # The board's own key driver, and the only thing in the stock image that can publish
  # EFI_SIMPLE_TEXT_INPUT_PROTOCOL on this tablet: no xHCI host controller and therefore no
  # USB keyboard, so without it gST->ConIn is ConSplitter's virtual handle with nothing
  # behind it (ConSplitter.c:497 installs it unconditionally) and every menu wait blocks
  # forever.  It is separate from UKE_VENDOR_HW on purpose: its DEPEX needs SMEM,
  # PlatformInfo, PMIC (PmicDxe) and TLMM only, none of the charger/PmicGlink fleet that
  # black-screens this board.
  UKE_VENDOR_BUTTONS             = 0

  # The board's own key driver: UkeButtonsDxe (ukePkg/Drivers/UkeButtonsDxe) publishes
  # EFI_SIMPLE_TEXT_INPUT_PROTOCOL and EFI_SIMPLE_TEXT_INPUT_EX_PROTOCOL on the keypad vendor
  # device path (gQcomKeypadDeviceGuid, QcomPkg.dec:44) that BootManager.c:51 already puts in
  # the ConIn variable, so ConPlatform marks the handle (ConPlatform.c:263-270) and ConSplitter
  # forwards keys to gST->ConIn (ConSplitter.c:3480, :497-498).
  #
  # It exists because the stock ButtonsDxe above needs /soc/buttons/{platform-key-maps,
  # gpio-configs,key-maps}, and no device tree this tablet ships has those nodes, so it is not
  # expected to publish anything here.  The two are alternative producers of the same protocol
  # on the same device path; this switch is the one this tree can test on its own
  # (UKE_VENDOR_BUTTONS=0 + UKE_BUTTONS_DRIVER=1 removes the vendor driver and keeps a keypad).
  # See work/analysis/uefi-keys.md for the key source it reads.
  UKE_BUTTONS_DRIVER             = 1

  # UkeButtonsDxe's key source (PcdUkePmicKeys): three single-byte SPMI reads per poll through
  # the PMIC arbiter's observer channel - the PMK8550 PON's KPDPWR/RESIN status bits and the
  # PMXR2230 GPIO 6 input level, addressed entirely from the live device tree and every
  # register offset taken from public Linux (see UkePmicKey.c for the file:line of each one).
  # 1: volume up/down move the menu highlight, power selects.
  # 0: the keypad device is published and no PMIC register is ever touched.  Use this to prove
  #    that a boot problem is the console plumbing rather than the SPMI read, or to boot a
  #    board where the arbiter window is not mapped.
  UKE_PMIC_KEYS                  = 1

  # Advanced Logger collector.  AdvancedLogDxe (Tools -> Advanced Logger, the rotating-QR log
  # exporter) is gated on gAdvancedLoggerProtocolGuid, and in this Mu revision the only producer
  # of that protocol is the DXE_CORE flavour of AdvLoggerPkg's logger library
  # (AdvLoggerPkg/Library/AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.c:434,449,480).  With this
  # switch at 1 the platform maps that library for DXE Core, sizes the buffer with
  # PcdAdvancedLoggerPages and points DebugLib at the Advanced Logger for the DXE module types,
  # with AdvancedLoggerHdwPortLib keeping the panel output (it writes through SerialPortLib,
  # i.e. FrameBufferSerialPortLib - AdvancedLoggerHdwPortLib.c:55-70).  With it at 0 the DSC is
  # back to today's configuration: BaseDebugLibSerialPort + FrameBufferSerialPortLib only, no
  # collector, and the exporter never dispatches.
  UKE_ADVANCED_LOGGER            = 1

  # Firmware exception survives the reset.  The AArch64 CpuExceptionHandlerLib
  # (Resources/MuPatches/Cpu-Exception-Persist.patch) copies the whole dump - vector,
  # exception type string, ESR/EC/IL, FAR, ELR, SP, LR, FP, X0 and the faulting image -
  # into the pram window at 0xA7605000 + 0x400 (UkePersist.h, UKE_PERSIST_CRASH), where
  # UkeBootMemoryDxe prints it on the next boot and puts a one-line summary in the menu.
  # 0 leaves the upstream handler byte for byte as it was: no pram write at all.
  UKE_PERSIST_EXCEPTION          = 1

  # Hand-off watchdog.  UkeHandoffDxe keeps a CNTPCT deadline while the firmware still
  # owns the machine and, when the payload/loader stops making observable progress for
  # PcdUkeHandoffTimeoutSeconds, resets the platform (gRT->ResetSystem (EfiResetCold),
  # i.e. PSCI SYSTEM_RESET) so the next boot lands in the UniXNU menu instead of a dark
  # screen that needs a long press.  The window closes for good at ExitBootServices, so
  # a kernel that takes minutes after the hand-off is never cut short; once the kernel
  # boots properly this is the switch to turn off.  The same flag also lets the patched
  # exception handler reset instead of dead-looping.
  #
  # Off for the round that measures the kernel's platform error.  The window covers the whole
  # payload load - DarwinBoot reads a 136 MiB collection, three trust caches, the GPU add-on and the
  # vroot out of the ramdisk - and that load makes no boot-service call this watchdog can observe,
  # so a load that runs past the deadline would be cut short by a cold reset mid-boot and the round
  # would report "reset during load" as if it were the kernel's fault.  Nothing is lost by waiting:
  # the panic this round looks for arrives after ExitBootServices, where the window is already
  # closed, so the watchdog could not have covered it anyway.  Turn it back on once the loader's
  # duration is known.
  UKE_HANDOFF_RESET              = 0

  #
  # 1 = leave the Gunyah virtual watchdog armed across the hand-off.
  #
  # Why: a kernel panic that happens before an IOPlatformExpert exists cannot restart the platform
  # (PEHaltRestartInternal returns -1), so the machine spins and the only way out is a long press -
  # which drops DRAM and with it the pram record that holds the panic text. With the watchdog armed,
  # Gunyah resets the VM when the guest stops petting it, and a VM reset keeps DRAM powered, so the
  # next boot's firmware can print the panic out of pram. Set back to 0 if the platform turns out to
  # reset during the menu or during a long payload load.
  UKE_KEEP_GUNYAH_WATCHDOG       = 1

  #
  # 0 = SM8635
  # 1 = SM7675
  #
  SOC_TYPE                       = 1 

!include PalawanPkg/PalawanPkg.dsc.inc

[PcdsFeatureFlag]
  #
  # Feature-flags, not FixedAtBuild: the library reads this one with FeaturePcdGet
  # (AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.c:144), and EDK2 refuses a FixedAtBuild
  # declaration of a PCD a module consumes as FeatureFlag (error 1002 "Mismatched PCD type").
  #
  # TRUE is what makes AdvancedLoggerLib honour PcdAdvancedLoggerBase at all: with FALSE it takes
  # the HOB path, or AllocateReservedPages (:449) when there is no pre-DXE log, and the buffer ends
  # up somewhere the kernel cannot find. See the note on the base address above.
  #
  # gAdvLoggerPkgTokenSpaceGuid.PcdAdvancedLoggerFixedInRAM|TRUE

[PcdsFixedAtBuild]
  #
  # DDR Memory
  #
  gArmTokenSpaceGuid.PcdSystemMemoryBase|0x80000000

  #
  # UEFI Stack
  #
  gArmPlatformTokenSpaceGuid.PcdCPUCoresStackBase|0xA760D000
  gArmPlatformTokenSpaceGuid.PcdCPUCorePrimaryStackSize|0x00100000

  #
  # SMBIOS
  #
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemManufacturer|"Xiaomi"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemModel|"Pad 7"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailModel|"uke"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemRetailSku|"Pad_7_uke"
  gSiliciumPkgTokenSpaceGuid.PcdSmbiosSystemBoardModel|"Pad 7"

  #
  # Simple Frame Buffer
  #
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferWidth|3200
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferHeight|2136
  gSiliciumPkgTokenSpaceGuid.PcdFrameBufferColorDepth|32

  #
  # Platform PEI
  #
  gQcomPkgTokenSpaceGuid.PcdPlatformType|"LA"

  #
  # USB log channel (UkeUsbLogDxe): seconds the mass-storage window stays open.
  #
  gUkePkgTokenSpaceGuid.PcdUkeUsbLogHoldSeconds|20

  #
  # The kernel's own panic log window. Verified against the shipped ADT:
  # /chosen/pram reg = 0x9FFE00000 + 0x200000 (devicetree.py writes it from
  # board.toml [payload.adt] panic_region; the pram node make-uke-adt.py builds
  # at 0xFF800000 does not reach the ADT). Keep the two in sync.
  #
  # The loader's output follows ReadyToBoot immediately, so hold the echoed log for 15 s.
  gUkePkgTokenSpaceGuid.PcdUkePanelHoldSeconds|8
  # XNU's embedded panic log, and the address matters: scripts/make-uke-adt.py writes the
  # ADT's /chosen/pram reg and embedded-panic-log-size from its own constants, and those are
  # PANIC_LOG_BASE = 0xFF800000 / PANIC_LOG_SIZE = 0x380000 (the llcc_lpi_region of the live
  # DT, which the UEFI memory map reserves under exactly that name). board.toml's panic_region
  # is not what the generator uses, so the firmware was reading 0x9FFE00000 - a window XNU
  # never writes - and every previous boot reported "0 KiB of text": the pram was all zeros.
  gUkePkgTokenSpaceGuid.PcdUkePramBase|0xFF800000
  gUkePkgTokenSpaceGuid.PcdUkePramSize|0x00380000
  gUkePkgTokenSpaceGuid.PcdUkeUsbHandoff|1
  gUkePkgTokenSpaceGuid.PcdUkeUsbProbeHoldSeconds|10
  #
  # The USB30 GDSC is power-gated at hand-off unless the firmware powers it: the
  # vendor ClockDxe that owns it black-screens this tablet, and the kernel's
  # QcomUsbQualify may only change CBCR ENABLE bits (it requires
  # CFG_GDSCR.POWER_UP_COMPLETE to be already set).  Set to 0 to hand the DWC3
  # over exactly as this firmware found it.
  #
  gUkePkgTokenSpaceGuid.PcdUkeUsbSnapshot|1
  gUkePkgTokenSpaceGuid.PcdUkeUsbSessionValid|1
  gUkePkgTokenSpaceGuid.PcdUkeUsbTimerProbe|1
  gUkePkgTokenSpaceGuid.PcdUkeUsbCoreProbe|1
  gUkePkgTokenSpaceGuid.PcdUkeUsbPhyDump|1
  gUkePkgTokenSpaceGuid.PcdUkeRamoopsBase|0xA7000000
  gUkePkgTokenSpaceGuid.PcdUkeRamoopsSize|0x00100000
  gUkePkgTokenSpaceGuid.PcdUkePageHoldSeconds|20
  gUkePkgTokenSpaceGuid.PcdUkeHeartbeatSeconds|1
  gUkePkgTokenSpaceGuid.PcdUkeHeartbeatStallHook|0
  gUkePkgTokenSpaceGuid.PcdUkeHeartbeatMarker|0

  #
  # Seconds without observable progress in the hand-off window before UkeHandoffDxe
  # resets the platform (UKE_HANDOFF_RESET). The board's timer events never fire
  # (UkeProgressDxe measures zero callbacks), so this is measured with CNTPCT_EL0 and
  # evaluated at the boot services the loader still calls - see UkeHandoffDxe.c.
  #
  gUkePkgTokenSpaceGuid.PcdUkeHandoffTimeoutSeconds|20
!if $(UKE_PERSIST_EXCEPTION) == 1
  gUkePkgTokenSpaceGuid.PcdUkePersistException|TRUE
!else
  gUkePkgTokenSpaceGuid.PcdUkePersistException|FALSE
!endif
!if $(UKE_HANDOFF_RESET) == 1
  gUkePkgTokenSpaceGuid.PcdUkeHandoffReset|TRUE
!else
  gUkePkgTokenSpaceGuid.PcdUkeHandoffReset|FALSE
!endif
!if $(UKE_KEEP_GUNYAH_WATCHDOG) == 1
  gUkePkgTokenSpaceGuid.PcdUkeKeepGunyahWatchdog|TRUE
!else
  gUkePkgTokenSpaceGuid.PcdUkeKeepGunyahWatchdog|FALSE
!endif
!if $(UKE_PMIC_KEYS) == 1
  gUkePkgTokenSpaceGuid.PcdUkePmicKeys|TRUE
!else
  gUkePkgTokenSpaceGuid.PcdUkePmicKeys|FALSE
!endif

  #
  # Advanced Logger exporter (UniXNUPkg/Driver/AdvancedLogDxe): the ASCII board name its
  # exported log file is prefixed with (log-capture.md section 1, step 3).  The PCD is VOID*
  # with the default "UniXNU" (UniXNUPkg.dec:56); the value must stay a quoted ASCII string.
  #
  gUniXNUPkgTokenSpaceGuid.PcdUniXNUDeviceModel|"uke"

!if $(UKE_ADVANCED_LOGGER) == 1
  #
  # Advanced Logger buffer.  AdvLoggerPkg.dec:126 defaults this to 1024 pages (4 MiB) with the
  # comment "The default allows for 4MB"; 64 pages = 256 KiB is used here instead, because the
  # buffer is allocated out of the DXE memory map (AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.c:449,
  # AllocateReservedPages) and 4 MiB of EfiReservedMemoryType would be a needless hole in the map
  # this firmware hands to XNU.  The log is a wrapping ring, so the size only bounds how much
  # history the QR viewer can show: 256 KiB is ~360 OneSend blocks of 720 bytes each, which is
  # far more than one scanning session consumes.
  #
  gAdvLoggerPkgTokenSpaceGuid.PcdAdvancedLoggerPages|64
  #
  # Fixed physical address (AdvLoggerPkg.dec:114, UINT64).  With PcdAdvancedLoggerBase = 0 the
  # DxeCore logger library allocates the buffer out of the DXE memory map
  # (AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.c:449), and the kernel has no way to learn where
  # it landed, so only the firmware could ever add to the log.  Naming the address here is what
  # lets driver/package/UkeAdvLogger.c append the kernel message buffer to the same buffer, so the
  # next boot's Tools -> Advanced Logger export carries the kernel log as well - no partition, no
  # filesystem, no storage driver, no twrp.
  #
  # 0x9FFE00000 is the last 2 MiB of DRAM and the only address that satisfies all three owners:
  # this firmware's memory map reports 0x9FFE00000..0x9FFFFFFFF as EfiReservedMemoryType while the
  # run below it is EfiConventionalMemory; dts/uke.dts ends its memory node at 0x9FFE00000 for
  # exactly this reservation; and the device board.toml stops owned_memory_size a gibibyte lower,
  # so XNU's VM never allocates it.  The kernel side maps it write-combining and only appends.
  # tools/check-adv-log.py in the device repository fails when this value, the page count, the
  # driver's UEK_ADV_BASE and the device tree disagree.
  #
  # REVERTED 2026-11-17: 0x9FFE00000 is NOT ours. This unit's firmware memory map reports
  #   0x8C0000000-0x9FFDEFFFF  EfiConventionalMemory (7)
  #   0x9FFDF0000-0x9FFFFFFF  EfiReservedMemoryType (0)
  # so the last 2 MiB belongs to the platform. A kernel that wrote its log there made the NEXT
  # firmware boot take a synchronous exception in ArmCpuDxe (CpuExceptionHandlerLib ASSERT),
  # reproducibly, on this unit. That also explains the old "pram region kills the boot" rounds
  # (b156/b158/b175): the region was never free. The logger keeps AllocateReservedPages.
  # gAdvLoggerPkgTokenSpaceGuid.PcdAdvancedLoggerBase|0x9FFE00000
!endif

[LibraryClasses]
  #
  # Memory Libraries
  #
  MemoryMapLib|ukePkg/Library/MemoryMapLib/MemoryMapLib.inf
  PlatformPeiLib|SiliciumNullPkg/Library/PlatformPeiLibNull/PlatformPeiLibNull.inf

  #
  # QCOM Libraries
  #
  ConfigurationMapLib|ukePkg/Library/ConfigurationMapLib/ConfigurationMapLib.inf
  FdtLib|MdePkg/Library/BaseFdtLib/BaseFdtLib.inf
  UniXNULib|UniXNUPkg/Library/UniXNULib/UniXNULib.inf

  #
  # Advanced Logger exporter libraries.  Both packages live under Common/Mu, which
  # DeviceBuild.py already lists in PackagesPath, so no new package root is needed.
  #   AdvancedLoggerAccessLib - reads the Advanced Logger memory buffer
  #                             (carries gAdvancedLoggerProtocolGuid in its DEPEX).
  #   QrEncoderLib            - encodes each 720-byte OneSend block as a QR bitmap.
  #
  AdvancedLoggerAccessLib|AdvLoggerPkg/Library/AdvancedLoggerAccessLib/AdvancedLoggerAccessLib.inf
  QrEncoderLib|MsGraphicsPkg/Library/QrEncoderLib/QrEncoderLib.inf

!if $(UKE_ADVANCED_LOGGER) == 1
#
# The Advanced Logger collector proper (UKE_ADVANCED_LOGGER, see [Defines]).  Three mappings per
# DXE module type, and the module type matters:
#
#   AdvancedLoggerLib    - the DXE_CORE instance is the *only* producer of
#                          gAdvancedLoggerProtocolGuid in this Mu revision (its constructor
#                          allocates the buffer and installs the protocol,
#                          AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.c:434-493); every other
#                          instance only consumes it.  DXE_DRIVER/UEFI_DRIVER/UEFI_APPLICATION
#                          get the Dxe instance, whose LIBRARY_CLASS covers exactly those three
#                          (AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf:17 - there is no instance
#                          that also covers DXE_RUNTIME_DRIVER, so runtime drivers stay on the
#                          plain serial DebugLib below).
#   DebugLib             - BaseDebugLibAdvancedLogger, so DEBUG() goes into the log buffer instead
#                          of vanishing into the panel.  This is where the exporter gets its
#                          content from: without it the protocol exists and the QR frames are
#                          empty.
#   AdvancedLoggerHdwPortLib - writes every message that goes into the buffer to the hardware port
#                          as well, and that port is SerialPortLib, i.e.
#                          FrameBufferSerialPortLib (SiliciumPkg.dsc.inc:162-163).  The on-panel
#                          DEBUG output this board is debugged with therefore survives the swap;
#                          AdvancedLoggerHdwPortWrite() is a one-line SerialPortWrite
#                          (AdvancedLoggerHdwPortLib.c:55-70) and pre-initialisation writes are
#                          not gated off (AdvancedLoggerLib/AdvancedLoggerHwPort.c:36-40).
#   AssertLib            - BaseDebugLibAdvancedLogger declares it (its .inf [LibraryClasses]); the
#                          AdvLoggerPkg instance is the one that routes asserts into the same log.
#
# With UKE_ADVANCED_LOGGER=0 none of this is present and DebugLib/SerialPortLib resolve to exactly
# the SiliciumPkg.dsc.inc pair the board boots with today.
#
[LibraryClasses.common.DXE_CORE]
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/DxeCore/AdvancedLoggerLib.inf
  AdvancedLoggerHdwPortLib|AdvLoggerPkg/Library/AdvancedLoggerHdwPortLib/AdvancedLoggerHdwPortLib.inf

[LibraryClasses.common.DXE_DRIVER]
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf
  AdvancedLoggerHdwPortLib|AdvLoggerPkg/Library/AdvancedLoggerHdwPortLib/AdvancedLoggerHdwPortLib.inf

[LibraryClasses.common.UEFI_DRIVER]
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf
  AdvancedLoggerHdwPortLib|AdvLoggerPkg/Library/AdvancedLoggerHdwPortLib/AdvancedLoggerHdwPortLib.inf

[LibraryClasses.common.UEFI_APPLICATION]
  AssertLib|AdvLoggerPkg/Library/AssertLib/AssertLib.inf
  DebugLib|AdvLoggerPkg/Library/BaseDebugLibAdvancedLogger/BaseDebugLibAdvancedLogger.inf
  AdvancedLoggerLib|AdvLoggerPkg/Library/AdvancedLoggerLib/Dxe/AdvancedLoggerLib.inf
  AdvancedLoggerHdwPortLib|AdvLoggerPkg/Library/AdvancedLoggerHdwPortLib/AdvancedLoggerHdwPortLib.inf
!endif

[Components]
  #
  # ACPI Tables
  #
  #uke/AcpiTables.inf
  UniXNUPkg/Application/UniXNU/UniXNU.inf
  UniXNUPkg/Driver/UniXNUDxe/UniXNUDxe.inf
  # Tools -> Advanced Logger: the rotating-QR firmware log exporter (log-capture.md).
  UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf
  ukePkg/Drivers/UkeBootMemoryDxe/UkeBootMemoryDxe.inf
  ukePkg/Drivers/UkeUsbLogDxe/UkeUsbLogDxe.inf
  ukePkg/Drivers/UkeProgressDxe/UkeProgressDxe.inf
  # Hand-off watchdog (UKE_HANDOFF_RESET): resets the platform when the payload stops
  # making progress in the hand-off window, so a stalled boot returns to the menu instead
  # of needing a long press. Listed in APRIORI so the gBS->StartImage hook exists before
  # BDS starts the payload, and here because APRIORI alone ships no FFS.
  ukePkg/Drivers/UkeHandoffDxe/UkeHandoffDxe.inf
!if $(UKE_BUTTONS_DRIVER) == 1
  # The board's own keypad device (see [Defines]): SimpleTextIn/InputEx on the keypad vendor
  # device path, built here so the protocol exists whether or not PmicDxe does.
  ukePkg/Drivers/UkeButtonsDxe/UkeButtonsDxe.inf
!endif
  DarwinBootPkg/Driver/DarwinBoot.inf
