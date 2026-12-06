// SPDX-License-Identifier: BSD-3-Clause
// uke (Xiaomi Pad 7, SM7675) UEFI memory map.
// Reserved-memory ranges come from the live stock DT (uke-live.dtb).
// UEFI-owned ranges follow the Mu-Silicium FD/stack layout used by muyu/sheng.
#include <Library/MemoryMapLib.h>

STATIC EFI_MEMORY_REGION_DESCRIPTOR gMemoryDescriptor[] = {
  {"gunyah_hyp_region@80000000", 0x80000000, 0x00E00000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"cpusys_vm_region@80e00000", 0x80E00000, 0x00400000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"tags_region@81200000", 0x81200000, 0x004E0000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"dump_display_region@816e0000", 0x816E0000, 0x00001000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"xbl_dtlog_region@81a00000", 0x81A00000, 0x00040000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"aop_image_region@81c00000", 0x81C00000, 0x00060000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"aop_cmd_db_region@81c60000", 0x81C60000, 0x00020000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"aop_config_region@81c80000", 0x81C80000, 0x00020000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"tme_crash_dump_region@81ca0000", 0x81CA0000, 0x00040000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"tme_log_region@81ce0000", 0x81CE0000, 0x00004000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"uefi_log_region@81ce4000", 0x81CE4000, 0x00010000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"chipinfo_region@81cf4000", 0x81CF4000, 0x00001000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"secdata_apss_region@81cff000", 0x81CFF000, 0x00001000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"smem_region@81d00000", 0x81D00000, 0x00200000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"adsp_mhi_region@81f00000", 0x81F00000, 0x00020000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"pvm_fw_region@824a0000", 0x824A0000, 0x00100000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"hyp_mem_database_region@825a0000", 0x825A0000, 0x00060000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"global_sync_region@82600000", 0x82600000, 0x00100000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"tz_stat_region@82700000", 0x82700000, 0x00100000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"qdss_apps_region@82800000", 0x82800000, 0x02000000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"xbl_ramdump_region@84a00000", 0x84A00000, 0x00200000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"dsm_partition_1_region@86b00000", 0x86B00000, 0x03700000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  // Stock live-os4.dts marks mpss_region@8bc00000 (205 MiB) status = "disabled" (Wi-Fi-only tablet, no cellular modem).
  // Expose the 2 MiB-aligned 204 MiB body (0x8BC00000..0x98800000) as Conv and keep the top 1 MiB guard before q6_mpss_dtb.
  {"mpss_region_reclaim@8bc00000", 0x8BC00000, 0x0CC00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"mpss_region_guard@98800000", 0x98800000, 0x00100000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"q6_mpss_dtb_region@98900000", 0x98900000, 0x00080000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"ipa_fw_region@98980000", 0x98980000, 0x00010000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"ipa_gsi_region@98990000", 0x98990000, 0x0000A000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"gpu_microcode_region@9899a000", 0x9899A000, 0x00002000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"video_region@9899c000", 0x9899C000, 0x00800000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"cvp_region@9919c000", 0x9919C000, 0x00700000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"cdsp_region@99900000", 0x99900000, 0x01400000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"q6_cdsp_dtb_region@9ad00000", 0x9AD00000, 0x00080000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"camera_region@9b300000", 0x9B300000, 0x00800000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"wpss_region@9bb00000", 0x9BB00000, 0x01900000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"adspslpi_region@9d400000", 0x9D400000, 0x04500000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"q6_adsp_dtb_region@a1900000", 0xA1900000, 0x00080000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"wlan_msa_region@a6400000", 0xA6400000, 0x00C00000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"xbl_sc_region@d8000000", 0xD8000000, 0x00040000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"cpucp_fw_region@d8040000", 0xD8040000, 0x001C0000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"reserved_region@d8200000", 0xD8200000, 0x000E0000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"qtee_region@d82e0000", 0xD82E0000, 0x00520000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"tatags_region@d8800000", 0xD8800000, 0x093B0000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"reserved_region@e1bb0000", 0xE1BB0000, 0x00190000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  {"Display Reserved", 0xE3940000, 0x02B00000, AddMem, MEM_RES, SYS_MEM_CAP, Reserv, WRITE_THROUGH_XN},
  // Stock live-os4.dts declares trust_ui_vm (68 MiB) and oem_vm (76 MiB) as shared-dma-pool + reusable (no no-map),
  // 2 MiB-aligned CMA RAM that macOS never uses; expose as Conv so DarwinBoot outside-memory reclaims +144 MiB.
  {"trust_ui_vm_region@f3800000", 0xF3800000, 0x04400000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"oem_vm_region@f7c00000", 0xF7C00000, 0x04C00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"llcc_lpi_region@ff800000", 0xFF800000, 0x00380000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  // GMU pool (the ADT's gmu-memory node): the physical pages of the GMU payloads, adopted by the
  // NativeAdreno driver over IODeviceMemory::withRange instead of allocated from the kernel VM.
  // Reserved here so neither UEFI's allocator nor the kernel ever hands these pages out. The
  // address sits in the otherwise unlisted 2-4 GiB hole (0xC3A00000..0xD8000000), where the
  // panic-pram experiment (0xC4000000) already proved writable DRAM.
  {"GMU Pool", 0xC8000000, 0x02000000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"FD Reserved", 0xA7000000, 0x00100000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  {"UEFI FD", 0xA7100000, 0x00500000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK},
  // The 5 MiB FD now ends exactly at 0xA7600000, so what used to be the tail of "UEFI FD Reserved"
  // is FD content. The one page that no region covered (0xA7600000-0xA7601000) is mapped here: the
  // b56 device round faulted with SP = 0xA7600F20 and FAR = 0xA7600F30, a write into exactly that
  // hole, so an unmapped stray page below the stack turns a deep call chain into a data abort with
  // no log at all.
  {"FD Tail", 0xA7600000, 0x00001000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"Info Blk", 0xA7601000, 0x00001000, AddMem, SYS_MEM, SYS_MEM_CAP, RtData, WRITE_BACK_XN},
  {"MMU PageTables", 0xA7602000, 0x00003000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"Log Buffer", 0xA7605000, 0x00008000, AddMem, SYS_MEM, SYS_MEM_CAP, RtData, WRITE_BACK_XN},
  // 1 MiB, not the project-wide 256 KiB: the vendor fleet (clock, PMIC, NPA, UFS, USB function)
  // took the stack past 300 KiB on the device, which is what the b56 fault above recorded.
  {"UEFI Stack", 0xA760D000, 0x00100000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"SEC Heap", 0xA770D000, 0x0008C000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"Sched Heap", 0xA7799000, 0x00400000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"FV Region", 0xA7B99000, 0x00400000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"UEFI RESV", 0xA7F99000, 0x00127000, AddMem, SYS_MEM, SYS_MEM_CAP, BsData, WRITE_BACK_XN},
  {"DXE Heap", 0xA80C0000, 0x09F40000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  // The ABL's initrd lands in the middle of the 2-3 GiB hole and must not be handed to the DXE
  // allocator. This unit's own /chosen says where it is:
  //     linux,initrd-start = 0xB5CF2000   linux,initrd-end = 0xB7FFEDAC
  // (work/analysis/ref/dt/live.dts:26-27), and the upstream uke device record measured the same
  // hazard as "live ABL initrd 0xB2D51000..0xB7FFF41C overlaps the former DXE Heap
  // 0xA8000000..0xC3A00000", fixing it by reserving the handoff before SEC/DXE and moving the heap
  // (unixnu-docs/upstream-docs/docs/zh/devices/uke.md §固件与启动). Both units place the ramdisk so
  // that it ends at 0xB8000000, so one 96 MiB reservation covers either.
  //
  // The heap is therefore two runs with this hole between them rather than one run that silently
  // contains it. Losing allocator space costs nothing here: the FD is 5 MiB.
  {"ABL initrd handoff", 0xB2000000, 0x06000000, AddMem, MEM_RES, UNCACHEABLE, Reserv, UNCACHED_UNBUFFERED_XN},
  // 0xB8000000-0xBAB00000 is left unmapped on purpose: the upstream record's fix starts its heap at
  // 0xBAB00000, and there is no evidence this board needs those 43 MiB.
  {"DXE Heap high", 0xBAB00000, 0x08F00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  // High DRAM banks from the live DT /memory reg (uke-live.dtb, 12 GB device): the SM7675 puts most
  // RAM above 4 GiB exactly like SM8550, and the two ranges are physically adjacent, so DarwinBoot's
  // RunEnd merges them into one 9 GiB conventional run (0x8C0000000..0xB00000000). Declared statically
  // the sheng way (uefi-sheng MemoryMapLib "DRAM bank 1 low/high"), because gDS->AddMemorySpace in
  // UkeBootMemoryDxe cannot map ranges outside the SEC page tables (its ADD_BELOW = SIZE_4GB).
  // 0x880000000/0x8B0000000/0x8B8100000 pieces are left out until the big run is validated.
  // 8 GB SKU: the high run is 0x8C0000000 + 0x140000000 (5 GiB, ends exactly at 0xA0000000) per this unit's
  // /memory reg. The 12 GB reference had two adjacent banks (0x8C0000000+0xC0000000 and 0x980000000+0x180000000)
  // merging into 9 GiB; mapping that much here would hand the allocator DRAM that does not exist below
  // 0xA0000000 and abort on first touch. Keep one bank until the kernel proves it needs the fragments
  // (0x880000000+0x2FB00000, 0x8B0000000+0x9F00000, 0x8BA100000+0x1E00000).
  // This one entry used to be the whole 5 GiB with type Conv, which handed XNU's own panic window to the
  // UEFI allocator: 0x9FFE00000-0xA0000000 is the tail of exactly this run, and it is the memory
  // [payload.adt] panic_region tells the kernel it owns (XNU maps it in check_for_panic_log() and
  // bzero()s the whole 2 MiB on the way in). While the window was ordinary free memory, the firmware and
  // the payload loader could allocate pages inside it, and the kernel then erased whatever they had put
  // there before it printed a single line - which is the shape of the b156 silence (pram node in: dead;
  // b158, node out: a live kernel with a panel message). The board-round evidence is direct: two boot
  // stamps this port wrote at 0x9FFDFF000 and inside the window came back as the same junk words on the
  // next boot, i.e. those pages were being reused within the boot that wrote them.
  //
  // So the tail is carved out and stays out: the window is Reserved (the kernel's own panic record, log
  // snapshots and staged beacons live there), and the 64 KiB below it is Reserved for this firmware's
  // boot stamps, which have to survive a boot to be readable at all.
  // 8 GB SKU high DRAM fragments below 0x8C0000000 (verified zero overlap with /reserved-memory in live-runtime.dtb).
  // Strictly 2 MiB-aligned (762 + 158 + 28 = +948 MiB) so ArmConfigureMmu() uses L2 block entries only and never
  // exhausts SEC's 3-page (12 KiB) MMU PageTables pool with L3 4 KiB splits.
  {"DRAM bank high frag1 0x880000000", 0x880000000, 0x02FA00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"DRAM bank high frag2 0x8B0000000", 0x8B0000000, 0x009E00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"DRAM bank high frag3 0x8BA200000", 0x8BA200000, 0x001C00000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"DRAM bank high 0x8C0000000", 0x8C0000000, 0x13FDF0000, AddMem, SYS_MEM, SYS_MEM_CAP, Conv, WRITE_BACK_XN},
  {"Uke Boot Stamps", 0x9FFDF0000, 0x00010000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"Uke Pram Window", 0x9FFE00000, 0x00200000, AddMem, SYS_MEM, SYS_MEM_CAP, Reserv, WRITE_BACK_XN},
  {"IMEM Base", 0x14680000, 0x0002A000, NoHob, MMAP_IO, INITIALIZED, Conv, NS_DEVICE},
  {"IMEM Cookie Base", 0x146AA000, 0x00016000, AddDev, MMAP_IO, INITIALIZED, Conv, NS_DEVICE},
  {"IPC_ROUTER_TOP", 0x00400000, 0x00100000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  // GCC (live DT: gcc: clock-controller@100000, reg <0x100000 0x1f4200>) was missing
  // from this map even though the vendor ClockDxe and UkeUsbLogDxe's USB hand-off
  // probe both read it, and an unmapped read is a data abort with no log line.
  {"GCC", 0x00100000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"SECURITY CONTROL", 0x00780000, 0x00007000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"QUP", 0x00800000, 0x00300000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"PRNG_CFG_PRNG", 0x010C0000, 0x0000C000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"CRYPTO0 CRYPTO", 0x01DC0000, 0x00040000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"CORE_TOP_CSR", 0x01F00000, 0x00100000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  // GFX: the whole 0x03D00000-aperture in one entry, deliberately not split. The live device tree
  // puts every GPU-side block inside these 1 MiB: the KGSL register block starts at 0x3d00000
  // (reg <0x3d00000 0x40000 0x3d50000 0x10000 0x3d61000 0x800 0x3d9e000 0x1000 ...>,
  // live.dts:13682), GPUCC at 0x3d90000 + 0xa000 (:13396) and the GPU SMMU at 0x3da0000 + 0x40000
  // plus 0x3de6000 (:15235) with two more pages at 0x3de8000/0x3dec000 (:15255).
  //
  // Why one entry matters: the vendor ClockDxe takes its GPUCC base from this registration, and a
  // board that exposed GPUCC/CPR/GPU-SMMU as separate partial ranges had the whole registration
  // rejected, leaving that base unset -- "partial GPUCC/CPR/SMMU resource HOBs made that whole-region
  // registration fail and left the ClockDxe GPUCC base unset. The board now exposes one complete GFX
  // Device MMIO region" (unixnu-docs/upstream-docs/docs/devices/oneplus13t.md:270).
  // ClockDxe is off in this build (Include/DXE.inc), so this is a prerequisite for turning it back
  // on, not a fix with an effect today; the KGSL ranges outside this aperture (0x10048000,
  // 0x10900000, 0x10b05000) still need their own entries before any GPU driver runs under UEFI.
  {"GFX", 0x03D00000, 0x00100000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"PERIPH_SS", 0x08800000, 0x00100000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"USB", 0x0A600000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"AOSS", 0x0B000000, 0x04000000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"TLMM", 0x0F000000, 0x01000000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"SMMU", 0x15000000, 0x00200000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
  {"APSS_HM", 0x17000000, 0x02000000, AddDev, MMAP_IO, UNCACHEABLE, MmIO, NS_DEVICE},
};

VOID
GetMemoryMap (
  OUT EFI_MEMORY_REGION_DESCRIPTOR **MemoryDescriptor,
  OUT UINT8                         *MemoryDescriptorCount
  )
{
  *MemoryDescriptor      = gMemoryDescriptor;
  *MemoryDescriptorCount = ARRAY_SIZE (gMemoryDescriptor);
}
