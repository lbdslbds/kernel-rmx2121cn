#!/usr/bin/env python3
"""Fail if Kconfig dropped a request or enabled excluded hardware subsystems."""
import argparse
import hashlib
import json
from pathlib import Path
import re

ASSIGN = re.compile(r"(CONFIG_[A-Za-z0-9_]+)=(.*)")
UNSET = re.compile(r"# (CONFIG_[A-Za-z0-9_]+) is not set")
# Choice members (including security/Kconfig.hardening) can be indented.
DEFINE = re.compile(r"^[ \t]*(?:menu)?config[ \t]+([A-Za-z0-9_]+)[ \t]*$", re.M)
MTK = re.compile(r"(?:^|_)(?:MEDIATEK|MTK)(?:_|$)|(?:^|_)MT\d{2,}(?:_|$)")
FRAMEWORKS = ["ARM_GIC", "ARM_GIC_V3", "ARM_GIC_V3_ITS", "ARM_GIC_V5", "ARM_AMBA",
              "ARM_PSCI_FW", "ARM_ARCH_TIMER", "OF", "OF_EARLY_FLATTREE", "OF_RESERVED_MEM",
              "DMA_DECLARE_COHERENT", "COMMON_CLK", "POWER_RESET", "POWER_SUPPLY", "SMP", "MMU"]
DERIVED = {"CONFIG_ARM64_VA_BITS": "39", "CONFIG_ARM64_PA_BITS": "48",
           "CONFIG_OF_RESERVED_MEM": "y", "CONFIG_DECOMPRESS_GZIP": "y"}


def parse(path):
    values = {}
    for line in path.read_text(encoding="utf-8").splitlines():
        match = ASSIGN.fullmatch(line) or UNSET.fullmatch(line)
        if not match:
            if line and not line.startswith("#"):
                raise ValueError(f"Unrecognized config line in {path.name}")
            continue
        name = match.group(1)
        if name in values:
            raise ValueError(f"Duplicate configuration symbol: {name}")
        values[name] = match.group(2) if len(match.groups()) == 2 else "n"
    return values


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--requested", type=Path, required=True)
    parser.add_argument("--config", type=Path, required=True)
    parser.add_argument("--cpu-policy", type=Path, required=True)
    parser.add_argument("--cpu-baseline", type=Path, required=True)
    parser.add_argument("--output", type=Path, required=True)
    parser.add_argument("--usb-gadget-lab", action="store_true")
    parser.add_argument("--usb-device", action="store_true")
    parser.add_argument("--ufs-lab", action="store_true")
    parser.add_argument("--ufs-ro", action="store_true")
    parser.add_argument("--mtk-restart", action="store_true")
    parser.add_argument("--cold-host", action="store_true")
    parser.add_argument("--ro-sim", action="store_true")
    args = parser.parse_args()
    report = {"schema_version": 1, "passed": False, "errors": [],
              "not_for_flashing": True, "phone_boot_tested": False}
    try:
        requested, actual = parse(args.requested), parse(args.config)
        cpu_policy = json.loads(args.cpu_policy.read_text())
        if cpu_policy["source_commit"] != "846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef":
            raise ValueError("CPU policy source revision differs")
        if cpu_policy["baseline_config_sha256"] != hashlib.sha256(args.cpu_baseline.read_bytes()).hexdigest():
            raise ValueError("CPU baseline digest differs from policy")
        if cpu_policy["merged_config_sha256"] != hashlib.sha256(args.requested.read_bytes()).hexdigest():
            raise ValueError("Effective requested configuration differs from CPU policy")
        cpu_mismatches = []
        for name, value in cpu_policy["preserved_required_values"].items():
            if actual.get(name, "n") != value:
                cpu_mismatches.append({"symbol": name, "expected": value, "actual": actual.get(name, "n")})
        for name in cpu_policy["mandatory_required_enabled"]:
            if actual.get(name) != "y":
                cpu_mismatches.append({"symbol": name, "expected": "y", "actual": actual.get(name, "n")})
        for inactive in cpu_policy["inactive_dependency"]:
            for name in (inactive["symbol"], inactive["disabled_feature"]):
                if actual.get(name, "n") != "n":
                    cpu_mismatches.append({"symbol": name, "expected": "n", "actual": actual.get(name)})
        if cpu_mismatches:
            report["errors"].append({"cpu_safeguard_mismatches": cpu_mismatches})
        declarations = {}
        for path in args.source.rglob("Kconfig*"):
            if not path.is_file():
                continue
            text = path.read_text(encoding="utf-8", errors="strict")
            for symbol in DEFINE.findall(text):
                declarations.setdefault("CONFIG_" + symbol, []).append(path.relative_to(args.source).as_posix())
        unknown = sorted(set(requested) - declarations.keys())
        if unknown:
            report["errors"].append({"unknown_requested_symbols": unknown})
        mismatches = []
        for name, value in {**requested, **DERIVED}.items():
            effective = actual.get(name, "n")
            if effective != value:
                mismatches.append({"symbol": name, "requested": value, "actual": effective})
        if mismatches:
            report["errors"].append({"required_value_mismatches": mismatches})
        platforms = sorted("CONFIG_" + symbol for symbol in DEFINE.findall(
            (args.source / "arch/arm64/Kconfig.platforms").read_text()) if symbol.startswith("ARCH_"))
        if not platforms or "CONFIG_ARCH_MEDIATEK" not in platforms:
            raise ValueError("ARM64 platform inventory could not be established from source")
        selected_platforms = [name for name in platforms if actual.get(name, "n") in ("y", "m")]
        selected_mtk = sorted(name for name, value in actual.items()
                              if value in ("y", "m") and MTK.search(name.removeprefix("CONFIG_")))
        modules = sorted(name for name, value in actual.items() if value == "m")
        expected_platforms = ["CONFIG_ARCH_MEDIATEK"] if args.ufs_lab else []
        if selected_platforms != expected_platforms:
            report["errors"].append({"expected_platform_families": expected_platforms,
                                     "enabled_platform_families": selected_platforms})
        expected_mtk = ["CONFIG_PHY_MTK_TPHY"] if args.usb_gadget_lab or args.usb_device else []
        if (args.cold_host != (actual.get("CONFIG_RMX_UFS_COLD") == "y") or
                args.cold_host and (not args.mtk_restart or any(actual.get("CONFIG_" + k) == "y"
                  for k in ("MTK_PMIC_WRAP", "MFD_MT6397", "SCSI_UFS_CRYPTO")))):
            report["errors"].append("Conflicting cold host configuration")
        if args.mtk_restart:
            localversion = '"-rmx2121-ufs-cold"' if args.cold_host else '"-rmx2121-ufs-mtk"'
            if (not args.ufs_ro or not args.usb_device or args.ro_sim or args.ufs_lab or
                    actual.get("CONFIG_LOCALVERSION") != localversion or
                    any(actual.get("CONFIG_" + key) != "y" for key in
                        ("RMX_UFS_MTK_PM", "HAVE_ARM_SMCCC", "ARM64", "PM"))):
                report["errors"].append("Unexpected MediaTek UFS restart configuration")
            expected_mtk.append("CONFIG_RMX_UFS_MTK_PM")
        if args.ufs_lab:
            expected_mtk = sorted(expected_mtk + ["CONFIG_ARCH_MEDIATEK", "CONFIG_MTK_TIMER",
                                                  "CONFIG_PHY_MTK_UFS", "CONFIG_SCSI_UFS_MEDIATEK"])
            required = ("BLOCK", "SCSI", "SCSI_DMA", "BLK_DEV_SD", "EFI_PARTITION", "SCSI_UFSHCD",
                        "SCSI_UFSHCD_PCI", "SCSI_UFSHCD_PLATFORM", "SCSI_UFS_MEDIATEK", "PHY_MTK_UFS",
                        "PCI", "PCI_HOST_GENERIC", "PCI_MSI", "DEVTMPFS", "ZONE_DMA", "ZONE_DMA32",
                        "BLK_DEV_DM", "EROFS_FS", "EROFS_FS_ZIP", "EXT4_FS")
            forbidden = ("SCSI_UFS_BSG", "BLK_DEV_BSG", "CHR_DEV_SG", "SCSI_UFS_CRYPTO", "MMC",
                         "DEVMEM", "NET", "USB_STORAGE", "WATCHDOG", "MODULES", "BLK_DEV_MD",
                         "DM_INIT", "DM_CRYPT", "DM_SNAPSHOT", "DM_VERITY")
            if (not args.usb_gadget_lab or args.usb_device or
                    any(actual.get("CONFIG_" + n) != "y" for n in required) or
                    any(actual.get("CONFIG_" + n, "n") != "n" for n in forbidden)):
                report["errors"].append("Unexpected UFS lab driver selection")
        elif args.ufs_ro:
            required = ("BLOCK", "SCSI", "SCSI_DMA", "BLK_DEV_SD", "EFI_PARTITION", "SCSI_UFSHCD",
                        "RMX_UFS_RO", "BLK_DEV_DM", "EROFS_FS", "EROFS_FS_ZIP", "EROFS_FS_XATTR")
            forbidden = ("SCSI_UFS_BSG", "BLK_DEV_BSG", "CHR_DEV_SG", "SCSI_UFS_CRYPTO", "MMC",
                         "PCI", "SCSI_UFSHCD_PLATFORM", "PHY_MTK_UFS", "SCSI_UFS_MEDIATEK",
                         "IOMMU_SUPPORT", "BLK_DEV_MD", "DM_INIT", "DM_CRYPT", "DM_SNAPSHOT",
                         "DM_VERITY", "EXT4_FS", "SCSI_SCAN_ASYNC", "RMX_SDB_DIAGNOSTIC")
            if args.ro_sim:
                forbidden = tuple(k for k in forbidden if k != "PCI") + ("SCSI_UFSHCD_PCI",)
                required += ("PCI", "PCI_HOST_GENERIC", "PCI_MSI", "USB_DUMMY_HCD")
            if (args.usb_device == args.ro_sim or args.usb_gadget_lab != args.ro_sim or
                    any(actual.get("CONFIG_" + n) != "y" for n in required) or
                    any(actual.get("CONFIG_" + n, "n") != "n" for n in forbidden)):
                report["errors"].append("Unexpected read-only UFS host selection")
        elif any(actual.get("CONFIG_" + n, "n") != "n" for n in ("BLOCK", "SCSI", "PCI", "SCSI_UFSHCD")):
            report["errors"].append("Unexpected block I/O support")
        if args.ufs_ro and args.ufs_lab:
            report["errors"].append("Physical and emulated storage cannot coexist")
        if args.ro_sim and not args.ufs_ro:
            report["errors"].append("Missing simulated read-only UFS policy")
        if selected_mtk != expected_mtk:
            report["errors"].append({"expected_mediatek_named_symbols": expected_mtk,
                                     "enabled_mediatek_named_symbols": selected_mtk})
        if args.usb_device:
            required = ("USB_MTU3", "USB_MTU3_GADGET", "PHY_MTK_TPHY", "GENERIC_PHY",
                        "USB_CONFIGFS_F_FS", "REGULATOR_FIXED_VOLTAGE", "DEVTMPFS", "FUTEX",
                        "ZONE_DMA", "ZONE_DMA32", "SWIOTLB", "WATCHDOG", "WATCHDOG_CORE",
                        "WATCHDOG_SYSFS", "WATCHDOG_HANDLE_BOOT_ENABLED")
            forbidden = ("USB_DUMMY_HCD", "USB_MTU3_HOST", "USB_MTU3_DUAL_ROLE",
                         "NET", "MODULES", "DEVMEM", "USB_STORAGE", "USB_XHCI_HCD")
            if not args.ufs_ro:
                forbidden += ("BLOCK",)
            if (args.usb_gadget_lab or any(actual.get("CONFIG_" + n) != "y" for n in required)
                    or any(actual.get("CONFIG_" + n, "n") != "n" for n in forbidden)):
                report["errors"].append("Unexpected phone USB driver selection")
        elif args.usb_gadget_lab:
            required = ("USB_DUMMY_HCD", "USB_MTU3", "USB_MTU3_GADGET", "PHY_MTK_TPHY",
                        "GENERIC_PHY", "USB_CONFIGFS_F_FS", "REGULATOR")
            if any(actual.get("CONFIG_" + name) != "y" for name in required):
                report["errors"].append("Incomplete USB lab driver selection")
        elif any(actual.get("CONFIG_" + name, "n") != "n" for name in ("USB_MTU3", "COMPILE_TEST")):
            report["errors"].append("MTU3 and cross-platform compile testing are confined to the USB lab")
        if modules:
            report["errors"].append({"module_valued_symbols": modules})
        report.update({
            "requested_config_sha256": hashlib.sha256(args.requested.read_bytes()).hexdigest(),
            "final_config_sha256": hashlib.sha256(args.config.read_bytes()).hexdigest(),
            "requested_count": len(requested),
            "cpu_default_policy": cpu_policy,
            "cpu_safeguard_mismatches": cpu_mismatches,
            "required_enabled": {name: value for name, value in requested.items() if value == "y"},
            "required_disabled": sorted(name for name, value in requested.items() if value == "n"),
            "required_other_values": {name: value for name, value in requested.items() if value not in ("y", "n")},
            "required_derived_values": DERIVED,
            "unknown_requested_symbols": unknown,
            "required_value_mismatches": mismatches,
            "arm64_platform_family_inventory": platforms,
            "enabled_platform_families": selected_platforms,
            "enabled_mediatek_named_symbols": selected_mtk,
            "module_valued_symbols": modules,
            "architecture_framework_values": {"CONFIG_" + name: actual.get("CONFIG_" + name, "n") for name in FRAMEWORKS},
            "source_locations_for_requests": {name: declarations.get(name, []) for name in requested},
            "limitations": [
                "This is a final configuration check, not proof of kernel execution or hardware safety.",
                "ARM64 selects generic AMBA, clocks, GIC variants, OF, power/reset and other infrastructure.",
                "OF reserved-memory allocation still runs, including dynamic size-based reservations.",
                "The USB phone build services an inherited TOPRGU timer. Other minimal builds leave watchdog hardware to firmware.",
                "MediaTek name scanning is additional evidence, not a formal inventory of every possible SoC-specific code path."]})
        report["passed"] = not report["errors"]
    except Exception as error:
        report["errors"].append(f"{type(error).__name__}: {error}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps({"passed": report["passed"], "errors": report["errors"]}))
    return 0 if report["passed"] else 1


if __name__ == "__main__":
    raise SystemExit(main())
