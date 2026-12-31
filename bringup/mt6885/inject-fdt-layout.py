#!/usr/bin/env python3
"""Install the measured physical FDT adaptor into a fixed ACK checkout."""
import argparse
from hashlib import sha256
import json
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys

HERE = Path(__file__).resolve().parent
SOURCE = "846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef"
SETUP = Path("arch/arm64/kernel/setup.c")
INPUTS = (SETUP, SETUP.with_name("rmx2121-layout.h"), SETUP.with_name("rmx2121-layout-data.h"))
LOG = "RMX618_LAYOUT: rejected handoff with status %d\\n"


def add_host_observation(source):
    """Wire read-only HCI into exact copies of the earlier handoff observer."""
    folder = source / SETUP.parent
    fdt = folder / "rmx2121-ufs-handoff-fdt.h"
    readout = folder / "rmx2121-ufs-handoff-readout.h"
    if (sha256(fdt.read_bytes()).hexdigest() != "3f18acdd877d1b616feb71eb7304b729824a888516101917f826d4d3ffc50b70" or
            sha256(readout.read_bytes()).hexdigest() != "242113986ddd442d7267bb8a6c26a54a9dd32b65070a47ea20c9aba705f9b62e"):
        raise ValueError("unexpected observer input")
    tree = fdt.read_text()
    guard = "if (host < 0 || phy < 0 || !rmx_match_usb_power_nodes(fdt))"
    checked = """int ap = fdt_path_offset(fdt, "/apmixed@1000c000");
	const fdt64_t pll_reg[] = {cpu_to_fdt64(0x1000c000), cpu_to_fdt64(0xe00)};
	const char pll_compat[] = "mediatek,apmixed\\0syscon";

	if (ap < 0 || fdt_getprop(fdt, ap, "status", NULL) ||
	    !rmx_property_matches(fdt, ap, "reg", pll_reg, sizeof(pll_reg)) ||
	    !rmx_property_matches(fdt, ap, "compatible", pll_compat, sizeof(pll_compat)))
		return false;

	"""
    payload = readout.read_text()
    policy = '#include "rmx2121-ufs-handoff-policy.h"'
    anchor = "rmx_ufs_boot = rmx_ufs_collect(rmx_ufs_fdt_ok, rmx_mtu3_allowed, chip, &io);"
    if tree.count(guard) != 1 or payload.count(policy) != 1 or payload.count(anchor) != 1:
        raise ValueError("unexpected observer hook count")
    fdt.write_text(tree.replace(guard, checked + guard), encoding="utf-8", newline="\n")
    payload = payload.replace("Never map UFSHCI, the M-PHY or any storage medium.",
                              "Guarded HCI status only. Do not touch the M-PHY or media.")
    payload = payload.replace(policy, policy + '\n#include "rmx2121-ufs-host-readout.h"')
    payload = payload.replace(anchor, anchor + "\n\trmx_hci_snapshot(base, &rmx_ufs_boot);")
    readout.write_text(payload, encoding="utf-8", newline="\n")


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--mode", choices=("qemu", "phone", "phone-usb-probe"), required=True)
    parser.add_argument("--source", type=Path, required=True)
    parser.add_argument("--model", type=Path, required=True)
    parser.add_argument("--diagnostics", type=Path, required=True)
    parser.add_argument("--verify-only", action="store_true")
    args = parser.parse_args()
    source = args.source
    inputs = INPUTS
    mirror = os.environ.get("RMX_MIRROR_CONSOLE", "0") == "1"
    device = os.environ.get("RMX_USB_DEVICE", "0") == "1"
    observe = os.environ.get("RMX_UFS_OBSERVE", "0") == "1"
    hci = os.environ.get("RMX_UFS_HCI_OBSERVE", "0") == "1"
    sdb = os.environ.get("RMX_UFS_SDB", "0") == "1"
    ro = os.environ.get("RMX_UFS_RO", "0") == "1"
    cold = os.environ.get("RMX_UFS_COLD", "0") == "1"
    if cold and not ro:
        raise ValueError("Cold board instrumentation requires the physical read-only host")
    if ro and (sdb or not hci):
        raise ValueError("Read-only UFSHCD requires a separate host with both observers")
    if sdb and not hci:
        raise ValueError("SDB requires both hardware observers")
    if hci and not observe:
        raise ValueError("HCI status requires the clock and regulator observer")
    if observe and not device:
        raise ValueError("UFS observation requires the existing USB diagnostic handoff")
    if device and (args.mode != "phone-usb-probe" or not mirror):
        raise ValueError("Device mode requires the mirrored phone diagnostic")
    ram = Path("fs/pstore/ram.c")
    if mirror:
        if args.mode not in ("qemu", "phone-usb-probe"):
            raise ValueError("Console duplication is confined to the diagnostic pair")
        inputs += (ram,)
    usb_readout = SETUP.with_name("rmx2121-usb-power-readout.h")
    snapshot = SETUP.with_name("rmx2121-usb-snapshot.h")
    if args.mode == "phone-usb-probe" or (args.mode == "qemu" and mirror):
        inputs += (snapshot,)
    if args.mode == "phone-usb-probe":
        inputs += (usb_readout,)
    if device:
        device_header = SETUP.with_name("rmx2121-usb-device-fdt.h")
        drivers = tuple(Path("drivers/usb/mtu3", name) for name in ("mtu3_plat.c", "mtu3_core.c"))
        drivers += (Path("drivers/phy/mediatek/phy-mtk-tphy.c"),)
        wdt = Path("drivers/watchdog/rmx-inherited.c")
        make = wdt.with_name("Makefile")
        inputs += (device_header, *drivers, wdt, make)
        if observe:
            handoff = {SETUP.with_name("rmx2121-ufs-" + name): HERE.parent / "ufs" / name
                       for name in ("handoff-fdt.h", "handoff-readout.h", "handoff-policy.h")}
            if hci:
                handoff.update({SETUP.with_name("rmx2121-ufs-" + name): HERE.parent / "ufs" / name
                                for name in ("host-readout.h", "host-policy.h")})
            if ro:
                handoff[SETUP.with_name("ro-board.h")] = HERE.parent / "ufs" / "ro-board.h"
                if cold:
                    handoff[SETUP.with_name("boot-origin.h")] = HERE.parent / "ufs" / "boot-origin.h"
                    handoff[SETUP.with_name("boot-port.h")] = HERE.parent / "ufs" / "boot-port.h"
            if sdb:
                handoff.update({SETUP.with_name(name): HERE.parent / "ufs" / name
                                for name in ("sdb-command.h", "sdb-engine.h", "sdb-driver.h")})
                sha_cfg = Path("lib/crypto/Kconfig")
                inputs += (sha_cfg,)
            inputs += tuple(handoff)

    def git(*command):
        return subprocess.check_output(["git", "-C", str(source), *command])

    if git("rev-parse", "HEAD").decode().strip() != SOURCE:
        raise ValueError("source commit mismatch")
    target = args.diagnostics / "measured-fdt-inputs.json"
    if mirror:
        if not args.verify_only:
            if sha256((source / ram).read_bytes()).hexdigest() != "39561700a9a9dd9598e2560ac081aaec07081f41cdfe8d2f22bd41a3f1e270d8":
                raise ValueError("Unexpected original ramoops driver")
            patch = str(HERE / "ramoops-mirror.patch")
            git("-c", "core.autocrlf=false", "apply", "--check", patch)
            git("-c", "core.autocrlf=false", "apply", patch)
        if sha256((source / ram).read_bytes()).hexdigest() != "4950a1239bcf38284ce6a079e16d076b8a4e9cf78af95abab4f0c659284def17":
            raise ValueError("Unexpected mirrored ramoops driver")
    if not args.verify_only:
        original = (source / SETUP).read_text()
        if (source / SETUP).read_bytes() != git("show", f"HEAD:{SETUP.as_posix()}"):
            raise ValueError("setup.c differs from pinned base")
        before = "static int num_standard_resources;"
        anchor = "\tif (!early_init_dt_scan(dt_virt, dt_phys)) {"
        if original.count(before) != 1 or original.count(anchor) != 1:
            raise ValueError("setup.c integration anchors changed")
        new = original.replace(before, '#include "rmx2121-layout.h"\n\n' + before)
        if device:
            for path in drivers:
                if (source / path).read_bytes() != git("show", "HEAD:" + path.as_posix()):
                    raise ValueError("USB driver input differs from the pinned checkout")
            git("-c", "core.autocrlf=false", "apply", "--whitespace=error", str(HERE / "mtu3-device.patch"))
            shutil.copyfile(HERE / "usb-device-fdt.h", source / device_header)
            original_make = git("show", "HEAD:" + make.as_posix())
            if (source / make).read_bytes() != original_make or (source / wdt).exists():
                raise ValueError("Unexpected watchdog source changes")
            shutil.copyfile(HERE / "inherited-watchdog.c", source / wdt)
            (source / make).write_bytes(original_make + b"\nobj-$(CONFIG_WATCHDOG_CORE) += rmx-inherited.o\n")
            new = "#define RMX_USB_DEVICE 1\n" + new
            if observe:
                for dest, original_header in handoff.items():
                    if (source / dest).exists():
                        raise ValueError("Unexpected handoff source")
                    shutil.copyfile(original_header, source / dest)
                new = "#define RMX_UFS_OBSERVE 1\n" + new
                if hci:
                    add_host_observation(source)
                if ro:
                    new = new.replace('#include "rmx2121-layout.h"',
                                      '#include "rmx2121-layout.h"\n#include "ro-board.h"')
                if sdb:
                    cfg = (source / sha_cfg).read_bytes()
                    if sha256(cfg).hexdigest() != "b2e4412e7289d8c9b494f1b8b718daa467326608a1a59a2da6e068a696972228":
                        raise ValueError("unexpected SHA library Kconfig")
                    (source / sha_cfg).write_bytes(cfg + b"\nconfig RMX_SDB_DIAGNOSTIC\n\tdef_bool y\n\tselect CRYPTO_LIB_SHA256\n")
                    new = new.replace('#include "rmx2121-layout.h"',
                                      '#include "rmx2121-layout.h"\n#include "sdb-driver.h"')
        setup = """	if (dt_virt) {
		int error = rmx_prepare_boot_fdt(dt_virt, dt_phys);

		if (error) {
			pr_crit("LOG", error);
			while (true)
				cpu_relax();
		}
	}
	if (!early_init_dt_scan(rmx_tree_buffer, __pa_symbol(rmx_tree_buffer))) {
""".replace("LOG", LOG).rstrip("\n")
        if cold:
            # Only access the original tree after validation, while dt_virt
            # is still mapped. Linux gets the sanitized copy as before.
            split = "\n\t}\n\tif (!early_init_dt_scan("
            if setup.count(split) != 1:
                raise ValueError("unexpected handoff boundary")
            setup = setup.replace(split, "\n\t\trmx_capture_origin(dt_virt);" + split)
        (source / SETUP).write_text(new.replace(anchor, setup), encoding="utf-8")
        shutil.copyfile(HERE / "fdt-measured-layout.h", source / INPUTS[1])
        if snapshot in inputs:
            shutil.copyfile(HERE / "usb-snapshot.h", source / snapshot)
        if args.mode == "phone-usb-probe":
            shutil.copyfile(HERE / "usb-power-readout.h", source / usb_readout)
        if observe:
            # Keep optional calls out of the validated USB-only sources. Even
            # inactive preprocessor lines can change the initcall symbol name.
            patch = str(HERE / "ufs-observe.patch")
            git("-c", "core.autocrlf=false", "apply", "--check", "--whitespace=error", patch)
            git("-c", "core.autocrlf=false", "apply", "--whitespace=error", patch)
            if cold:
                git("-c", "core.autocrlf=false", "apply", "--whitespace=error", str(HERE / "mtu3-cold.patch"))
        subprocess.run([sys.executable, str(HERE / "fdt-measured-layout.py"),
                        "--mode", args.mode, "--model", str(args.model),
                        "--output", str(source / INPUTS[2]),
                        *(["--mirror-console"] if mirror else [])], check=True)

    actual = {path.as_posix(): sha256((source / path).read_bytes()).hexdigest() for path in inputs}
    if observe:
        expected = {
            INPUTS[1]: "62058101490fcbfb2532e8d35fae7275663703400b9f6596e85a01806b484733",
            usb_readout: "dd5e54e25b5e2ba6171abc4ff7343f62d195b68c9148f3c04cd247715c030865",
        }
        if cold:
            expected[usb_readout] = "5bf7f19be0b716e56dad857a3aa1f6ccfdc8eb52dc4a8517fc466e89dc219ece"
            expected[drivers[1]] = "d768649d9014fb7c05d9376541a77d56fe1248387777e26fb9d4a9f6a9f0103c"
        if any(actual[path.as_posix()] != digest for path, digest in expected.items()):
            raise ValueError("unexpected observation hook integration")
    report = {"mode": args.mode, "source_commit": SOURCE, "files": actual,
              "source_model_sha256": sha256(args.model.read_bytes()).hexdigest()}
    if mirror:
        report["mirror_oem_console"] = True
    if device:
        report["usb_device_only"] = True
    if observe:
        report["ufs_prerequisite_snapshot_only"] = not hci
        if hci:
            report["ufs_host_register_snapshot_only"] = not (sdb or ro)
        if ro:
            report["ufs_ro_host"] = True
        if sdb:
            report["ufs_bounded_polled_reader"] = True
    if args.verify_only:
        if json.loads(target.read_bytes()) != report:
            raise ValueError("measured layout source changed during construction")
    else:
        target.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()
