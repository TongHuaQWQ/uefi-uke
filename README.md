# uefi-uke (Project Silicium UEFI for Xiaomi Pad 7 / `uke`)

> **Fork notice (`TongHuaQWQ/uefi-uke`, branch `uke`)**: Fork of [`Allenwdk/uefi-uke`](https://github.com/Allenwdk/uefi-uke) (Mu-Silicium) customized for running **macOS 27.3 (`26C5035r`)** via **[UniXNU](https://github.com/TongHuaQWQ/UniXNU)** + **[macOS-ForUke](https://github.com/TongHuaQWQ/macOS-ForUke)** + **[DarwinBoot (`r16-uke`)](https://github.com/TongHuaQWQ/DarwinBoot)** on **Xiaomi Pad 7 / POCO Pad X1 (`uke`, SM7675 / Adreno 732, 8 GiB RAM)**.
>
> Key additions in this fork (hardware-verified at **7.20 GiB / 7.73 GB** usable RAM on `bt202i`):
> - **`MemoryMapLib.c`**: Exposes stock-reusable CMA regions (`trust_ui_vm_region@f3800000` 68 MiB, `oem_vm_region@f7c00000` 76 MiB) and stock-disabled Wi-Fi-only `mpss_region@8bc00000` (204 MiB 2 MiB-aligned body with 1 MiB top guard) as `Conv` for XNU R16 dynamic memory reclaim.
> - **Board DXE drivers**: `UkeBootMemoryDxe` (pram panic reader & memory status), `UkeButtonsDxe` (PMIC hardware keys), `UkeHandoffDxe`, `UkeProgressDxe`, `UkeUsbLogDxe`, and `Resources/MuPatches/Cpu-Exception-Persist.patch`.
> - **Compliance**: No proprietary Qualcomm/Xiaomi UEFI binaries are distributed in this repository (generate/supply locally via `Platforms/Xiaomi/ukePkg/Tools/gen-vendor-binaries.py`).

## Build

```sh
./.venv-edk2/bin/python3 build_uefi.py -d uke -r DEBUG
```

<!-- ![Banner](https://github.com/Project-Silicium/Mu-Silicium/blob/main/Resources/Pictures/Banner.png) -->

## Description

This Project focuses on Making ARM-Based Devices Boot Operating Systems like Windows or Linux using Custom UEFI Firmware.

## Resources

- [Status](Status.md)
- [Building](Building.md)
- [Guides](https://github.com/Project-Silicium/Guides/blob/main/README.md)
- [Discord Server](https://discord.gg/Dx2QgMx7Sv)

## Frequently asked Questions

### **Is my Device Supported in this Project?**
- To Check if your Device is Supported, Take a Look at the Status Page Referenced in the Section Above.

### **What do I do if my Device isn't Supported in this Project?**
- We made some Guides that Explain How to Port your Device that are Referenced in the Section Above.

## Credits

[Microsoft](https://github.com/microsoft/) for their [Project Mu](https://microsoft.github.io/mu/) which Powers this Project. <br>
[WOA-Project](https://github.com/WOA-Project/) for their [mu_andromeda_platforms](https://github.com/WOA-Project/mu_andromeda_platforms/) which is used as Base for this Project. <br>
[Project Aloha](https://github.com/Project-Aloha/) for their [mu_aloha_platforms](https://github.com/Project-Aloha/mu_aloha_platforms/) which is used as Reference for some SoCs. <br>
[Open Surface RT](https://openrt.gitbook.io/open-surfacert/) for their Help on Tegra Related Stuff.

[sonic011gamer](https://github.com/sonic011gamer/) and [halal-beef](https://github.com/halal-beef/) for their Amazing Work on Exynos Related Stuff.

## License

All code except drivers in `GPLDrivers` & `GPLApplications` & `GPLLibrary` directories are licensed under BSD-2-Clause. <br />
GPL Drivers are licensed under `GPLv2` or later license.
