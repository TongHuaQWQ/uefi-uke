  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/EnvDxe/EnvDxe.inf
!endif

  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf

!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/ShmBridgeDxe/ShmBridgeDxeLA.inf
  INF Binaries/uke/QcomPkg/Drivers/TzDxe/ScmDxeCompat.inf
  INF Binaries/uke/QcomPkg/Drivers/TzDxe/TzDxeLA.inf
!endif

  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/ProjectInfoDxe/ProjectInfoDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/HWIODxe/HWIODxe.inf
  INF Binaries/uke/QcomPkg/Drivers/I2CDxe/I2CDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PmicDxe/PmicDxeLa.inf
!endif

  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF ukePkg/Drivers/UkeBootMemoryDxe/UkeBootMemoryDxe.inf
  # The heartbeat is listed in APRIORI, but a module only reaches the FV from this list:
  # APRIORI.inc alone put the GUID in the APRIORI file and shipped no FFS for it.
  INF ukePkg/Drivers/UkeProgressDxe/UkeProgressDxe.inf
  # Hand-off watchdog (UKE_HANDOFF_RESET, uke.dsc): resets the platform when the payload
  # stops making progress in the hand-off window. In APRIORI as well, but a module only
  # reaches the FV from this list.
  INF ukePkg/Drivers/UkeHandoffDxe/UkeHandoffDxe.inf
  # The XNU loader is part of the firmware: a driver loaded from a volume is
  # refused by the image verification of this build.
  INF DarwinBootPkg/Driver/DarwinBoot.inf
  # Tools -> Advanced Logger (log-capture.md section 1): publishes the rotating-QR
  # firmware log exporter as a UniXNU menu plugin.  Deliberately NOT in APRIORI.inc: its
  # DEPEX waits for gAdvancedLoggerProtocolGuid (AdvancedLogDxe.inf), and APRIORI entries are
  # scheduled without evaluating DEPEX (Dispatcher.c:1435-1439), which would start it on a
  # platform that has no log collector at all.
  INF UniXNUPkg/Driver/AdvancedLogDxe/AdvancedLogDxe.inf
  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF FatPkg/EnhancedFatDxe/Fat.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

!if $(UKE_VENDOR_HW) == 1 && $(UKE_VENDOR_STORAGE) == 1
  INF Binaries/uke/QcomPkg/Drivers/UFSDxe/UFSDxe.inf
!endif
!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  # The IPC transports stay out: IPCCDxe, Smp2pDxe and GlinkDxe are the RPM/PMIC-glink
  # path, which nothing in this image uses (USB needs SPMI/PMIC, GCC clocks and the
  # DWC3 function controller). Two device rounds died on them - b70 at GlinkDxe with
  # SMP2P absent and b71 at Smp2pDxe with it present - and APRIORI dispatches without
  # evaluating DEPEX, so a driver that is listed there runs even when its dependency is
  # missing and the vendor code then walks a NULL pointer.
  INF Binaries/uke/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  # ClockDxe is out: it reconfigures the whole GCC tree from BSP data and the b75 round
  # shows the boot dying on it (last dispatcher line, then a black screen that does not
  # reset). The USB work does not need it - QcomXnuUsbDebug only checks the inherited
  # GDSC/BCR/CBCR state, and UkeUsbLogDxe reads that state out at ReadyToBoot - so this
  # round measures whether the boot gets past the point where ClockDxe used to run.
!if $(UKE_VENDOR_CLOCK) == 1
  # Ahead of SPMIDxe: the SPMI controller is one of the things ClockDxe clocks, and an access to
  # it while unclocked is the 0xC7E5008 synchronous external abort this board has already produced.
  INF Binaries/uke/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
!endif
  INF Binaries/uke/QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/ICBDxe/ICBDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/SmemDxe/SmemDxe.inf
!endif
  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf

!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/RscDxe/RscDxe.inf
!endif

  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf

  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf

  # Headless until stock uke framebuffer data is available.
!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/SPIDxe/SPIDxe.inf
!if $(UKE_VENDOR_STORAGE) == 1
  INF Binaries/uke/QcomPkg/Drivers/SdccDxe/SdccDxe.inf
!endif
  INF Binaries/uke/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf

  # USE_CUSTOM_DISPLAY_DRIVER = 1: stock uke display chain (board DEPEX glue,
  # unchanged vendor DisplayDxe with the N81A panel data from RAW.inc).
  # Otherwise SimpleFbDxe publishes a GOP on the frame buffer the previous
  # stage left scanning out.
!endif

  # Headless until stock uke framebuffer data is available.

# No xHCI host driver in the stock uke image: uke exposes USB device mode only
# (Dwc3 function controller).
!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  #INF Binaries/uke/QcomPkg/Drivers/XhciDxe/XhciDxe.inf
!endif

!if $(UKE_VENDOR_HW) == 1
  # ButtonsDxe is NOT in this block any more: it is gated by UKE_VENDOR_BUTTONS below so the
  # key driver can ship without the charger/PmicGlink fleet.
  INF Binaries/uke/QcomPkg/Drivers/ChargerExDxe/ChargerExDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf
  # QcomChargerDxeLA arms a hardware watchdog (logfs: "ChargerPlatform_Init
  # Enabled WDOG."), so it stays out of the USB-only image that has no charger
  # task to pet it.
  INF Binaries/uke/QcomPkg/Drivers/QcomChargerDxe/QcomChargerDxeLA.inf
  INF Binaries/uke/QcomPkg/Drivers/TsensDxe/TsensDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/LimitsDxe/LimitsDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf
!endif

# The panel key driver (log-capture.md section 2 expects volume keys for up/down and
# power/Enter for back).  It publishes EFI_SIMPLE_TEXT_INPUT_PROTOCOL on a handle whose
# device path is the keypad vendor node (d7f58a0e-bed2-4b5a-bb43-8ab23dd0e2b0) that
# SiliciumPkg's BootManager.c:51 already puts into the ConIn variable, which is what
# ConPlatform.c:270-300 requires before it marks a handle as a console-in device.
!if $(UKE_VENDOR_BUTTONS) == 1
  INF Binaries/uke/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
!endif

# UkeButtonsDxe (UKE_BUTTONS_DRIVER): the keypad device this tree can actually build.  It
# publishes SimpleTextIn / SimpleTextInputEx on the same keypad vendor device path
# (gQcomKeypadDeviceGuid, QcomPkg.dec:44) that BootManager.c:51 already puts into the ConIn
# variable, which is what ConPlatform.c:263-270 requires before it marks a handle as a
# console-in device.  It is deliberately NOT in APRIORI.inc: its DEPEX is TRUE, it locates
# PmicDxe's PON protocol lazily at the first WaitForKey, and APRIORI entries are started
# without a DEPEX evaluation (Dispatcher.c:1435-1439), so listing it there would buy nothing
# and lose the dispatch-order protection this list gets.
!if $(UKE_BUTTONS_DRIVER) == 1
  INF ukePkg/Drivers/UkeButtonsDxe/UkeButtonsDxe.inf
!endif

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

# UsbConfigDxe/UsbDeviceDxe drive the standard-request side of the function
# controller; UsbMsdDxe is the disk gadget, which this image does not want (the
# board's own UkeUsbLogDxe serves the log disk).
!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/UsbInitDxe/UsbInitDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/UCDxe/UCDxe.inf
!endif

!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/RNGDxe/RngDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf
!endif
