APRIORI DXE {
  INF MdeModulePkg/Core/Dxe/DxeMain.inf
  INF MdeModulePkg/Universal/PCD/Dxe/Pcd.inf

!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/EnvDxe/EnvDxe.inf
!endif

  INF MdeModulePkg/Universal/ReportStatusCodeRouter/RuntimeDxe/ReportStatusCodeRouterRuntimeDxe.inf
  INF MdeModulePkg/Universal/StatusCodeHandler/RuntimeDxe/StatusCodeHandlerRuntimeDxe.inf
  INF MdeModulePkg/Core/RuntimeDxe/RuntimeDxe.inf
  INF ArmPkg/Drivers/CpuDxe/CpuDxe.inf
  INF ArmPkg/Drivers/ArmGicDxe/ArmGicDxe.inf
  INF EmbeddedPkg/MetronomeDxe/MetronomeDxe.inf
  INF ArmPkg/Drivers/TimerDxe/TimerDxe.inf

  # Heartbeat: first driver that can own a timer, and before every vendor driver, so the
  # one-second gunyah watchdog pet already runs while the vendor fleet dispatches. A boot
  # that dies there leaves no output at all, and "hung" and "watchdog reset" look the same
  # in a photograph unless something is still counting on the panel.
  INF ukePkg/Drivers/UkeProgressDxe/UkeProgressDxe.inf

  # Hand-off watchdog (UKE_HANDOFF_RESET, uke.dsc): it replaces gBS->StartImage/Stall/
  # WaitForEvent/ExitBootServices, so it has to dispatch before BDS starts the payload.
  # Nothing it does happens before a payload image is started, so an early slot only costs
  # the probe that finds out whether timer events work on this board.
  INF ukePkg/Drivers/UkeHandoffDxe/UkeHandoffDxe.inf

!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/SmemDxe/SmemDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/DALSYSDxe/DALSYSDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/HWIODxe/HWIODxe.inf
  INF Binaries/uke/QcomPkg/Drivers/ChipInfoDxe/ChipInfoDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PlatformInfoDxe/PlatformInfoDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/ProjectInfoDxe/ProjectInfoDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/HALIOMMUDxe/HALIOMMUDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/ULogDxe/ULogDxe.inf
  # SMP2P publishes the protocol GlinkDxe's DEPEX waits for (52858ad7-...). Without it the
  # dispatcher still calls GlinkDxe's entry (APRIORI ignores DEPEX) and the vendor code walks
  # a NULL protocol pointer: b70 black-screened and reset on exactly that line.
  # The IPC transports stay out: IPCCDxe, Smp2pDxe and GlinkDxe are the RPM/PMIC-glink
  # path, which nothing in this image uses (USB needs SPMI/PMIC, GCC clocks and the
  # DWC3 function controller). Two device rounds died on them - b70 at GlinkDxe with
  # SMP2P absent and b71 at Smp2pDxe with it present - and APRIORI dispatches without
  # evaluating DEPEX, so a driver that is listed there runs even when its dependency is
  # missing and the vendor code then walks a NULL pointer.
  INF Binaries/uke/QcomPkg/Drivers/CmdDbDxe/CmdDbDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PwrUtilsDxe/PwrUtilsDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/NpaDxe/NpaDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/RpmhDxe/RpmhDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/VcsDxe/VcsDxe.inf
  # ClockDxe is out: it reconfigures the whole GCC tree from BSP data and the b75 round
  # shows the boot dying on it (last dispatcher line, then a black screen that does not
  # reset). The USB work does not need it - QcomXnuUsbDebug only checks the inherited
  # GDSC/BCR/CBCR state, and UkeUsbLogDxe reads that state out at ReadyToBoot - so this
  # round measures whether the boot gets past the point where ClockDxe used to run.
  INF Binaries/uke/QcomPkg/Drivers/ICBDxe/ICBDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/ShmBridgeDxe/ShmBridgeDxeLA.inf
  INF Binaries/uke/QcomPkg/Drivers/TzDxe/ScmDxeCompat.inf
  INF Binaries/uke/QcomPkg/Drivers/TLMMDxe/TLMMDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/I2CDxe/I2CDxe.inf
!if $(UKE_VENDOR_CLOCK) == 1
  # Ahead of SPMIDxe: the SPMI controller is one of the things ClockDxe clocks, and an access to
  # it while unclocked is the 0xC7E5008 synchronous external abort this board has already produced.
  INF Binaries/uke/QcomPkg/Drivers/ClockDxe/ClockDxe.inf
!endif
  INF Binaries/uke/QcomPkg/Drivers/SPMIDxe/SPMIDxe.inf
!endif

  INF MdeModulePkg/Universal/ResetSystemRuntimeDxe/ResetSystemRuntimeDxe.inf

!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/PmicDxe/PmicDxeLa.inf
!endif

# The key driver, placed after every producer its DEPEX names that is dispatched above:
# SmemDxe, PlatformInfoDxe, TLMMDxe and PmicDxe.  Position is the only protection it gets:
# an APRIORI entry is started without a DEPEX evaluation (Dispatcher.c:1424-1431 sets
# Dependent = FALSE and logs "RESULT = TRUE (Apriori)"), so if one of those four is moved
# out or dies, ButtonsDxe runs anyway and its own "ButtonsInit: failed to locate ..."
# asserts are reached.  The same driver is listed in DXE.inc to reach the FV at all.
!if $(UKE_VENDOR_BUTTONS) == 1
  INF Binaries/uke/QcomPkg/Drivers/ButtonsDxe/ButtonsDxe.inf
!endif

  INF MdeModulePkg/Universal/Disk/DiskIoDxe/DiskIoDxe.inf
  INF MdeModulePkg/Universal/Disk/PartitionDxe/PartitionDxe.inf
  INF MdeModulePkg/Universal/Disk/UnicodeCollation/EnglishDxe/EnglishDxe.inf

!if $(UKE_VENDOR_HW) == 1 && $(UKE_VENDOR_STORAGE) == 1
  INF Binaries/uke/QcomPkg/Drivers/SdccDxe/SdccDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/UFSDxe/UFSDxe.inf
!endif

  INF FatPkg/EnhancedFatDxe/Fat.inf

!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/TzDxe/TzDxeLA.inf
!endif

  INF MdeModulePkg/Universal/Variable/RuntimeDxe/VariableRuntimeDxe.inf

!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/DDRInfoDxe/DDRInfoDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/FeatureEnablerDxe/FeatureEnablerDxe.inf
!endif
!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/PILProxyDxe/PILProxyDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PILDxe/PILDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/SPSSDxe/SPSSDxe.inf
!endif

  # UsbConfigDxe's DEPEX needs gEfiAcpiSdtProtocolGuid; see uke.fdf.
  INF MdeModulePkg/Universal/Acpi/AcpiTableDxe/AcpiTableDxe.inf

  INF SiliciumPkg/Drivers/SimpleFbDxe/SimpleFbDxe.inf
  INF MdeModulePkg/Universal/WatchdogTimerDxe/WatchdogTimer.inf
  INF MdeModulePkg/Universal/SecurityStubDxe/SecurityStubDxe.inf
  INF EmbeddedPkg/EmbeddedMonotonicCounter/EmbeddedMonotonicCounter.inf
  INF EmbeddedPkg/RealTimeClockRuntimeDxe/RealTimeClockRuntimeDxe.inf
  INF MdeModulePkg/Universal/PrintDxe/PrintDxe.inf
  INF MdeModulePkg/Universal/DevicePathDxe/DevicePathDxe.inf
  INF MdeModulePkg/Universal/CapsuleRuntimeDxe/CapsuleRuntimeDxe.inf
  INF MdeModulePkg/Universal/HiiDatabaseDxe/HiiDatabaseDxe.inf
  INF MdeModulePkg/Universal/BdsDxe/BdsDxe.inf

# No xHCI host driver in the stock uke image: uke exposes USB device mode only
# (Dwc3 function controller).  UsbPwrCtrlDxe publishes the protocol that
# UsbfnDwc3Dxe's DEPEX waits for, so the two travel together.
!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/UsbPwrCtrlDxe/UsbPwrCtrlDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/UsbfnDwc3Dxe/UsbfnDwc3Dxe.inf
  #INF Binaries/uke/QcomPkg/Drivers/XhciDxe/XhciDxe.inf
!endif

!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/SPIDxe/SPIDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/PmicGlinkDxe/PmicGlinkDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/QcomChargerDxe/QcomChargerDxeLA.inf
  INF Binaries/uke/QcomPkg/Drivers/ChargerExDxe/ChargerExDxe.inf
!endif

  INF MdeModulePkg/Bus/Usb/UsbBusDxe/UsbBusDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbKbDxe/UsbKbDxe.inf
  INF MdeModulePkg/Bus/Usb/UsbMassStorageDxe/UsbMassStorageDxe.inf

!if $(UKE_VENDOR_HW) == 1 || $(UKE_VENDOR_USB) == 1
  INF Binaries/uke/QcomPkg/Drivers/UsbDeviceDxe/UsbDeviceDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/UsbConfigDxe/UsbConfigDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/UCDxe/UCDxe.inf
!endif

!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/UsbMsdDxe/UsbMsdDxe.inf
  # ButtonsDxe is gated by UKE_VENDOR_BUTTONS below, not by UKE_VENDOR_HW.
  INF Binaries/uke/QcomPkg/Drivers/TsensDxe/TsensDxe.inf

  # Headless until stock uke framebuffer data is available.

  INF Binaries/uke/QcomPkg/Drivers/LimitsDxe/LimitsDxe.inf
  # Headless until stock uke framebuffer data is available.
  INF Binaries/uke/QcomPkg/Drivers/GpiDxe/GpiDxe.inf
  INF Binaries/uke/QcomPkg/Drivers/RNGDxe/RngDxe.inf
!endif

  INF EmbeddedPkg/SimpleTextInOutSerial/SimpleTextInOutSerial.inf
  INF MdeModulePkg/Universal/Console/ConPlatformDxe/ConPlatformDxe.inf
  INF MdeModulePkg/Universal/Console/ConSplitterDxe/ConSplitterDxe.inf
  INF MdeModulePkg/Universal/Console/GraphicsConsoleDxe/GraphicsConsoleDxe.inf

!if $(UKE_VENDOR_HW) == 1
  INF Binaries/uke/QcomPkg/Drivers/RscDxe/RscDxe.inf
!endif
}
