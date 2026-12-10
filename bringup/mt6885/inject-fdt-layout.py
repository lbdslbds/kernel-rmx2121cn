#!/usr/bin/env python3
"""Install the measured physical FDT adaptor into a fixed ACK checkout."""
import argparse
from hashlib import sha256
import json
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
    usb_readout = SETUP.with_name("rmx2121-usb-power-readout.h")
    if args.mode == "phone-usb-probe":
        inputs += (usb_readout,)

    def git(*command):
        return subprocess.check_output(["git", "-C", str(source), *command])

    if git("rev-parse", "HEAD").decode().strip() != SOURCE:
        raise ValueError("source commit mismatch")
    target = args.diagnostics / "measured-fdt-inputs.json"
    if not args.verify_only:
        original = (source / SETUP).read_text()
        if (source / SETUP).read_bytes() != git("show", f"HEAD:{SETUP.as_posix()}"):
            raise ValueError("setup.c differs from pinned base")
        before = "static int num_standard_resources;"
        anchor = "\tif (!early_init_dt_scan(dt_virt, dt_phys)) {"
        if original.count(before) != 1 or original.count(anchor) != 1:
            raise ValueError("setup.c integration anchors changed")
        new = original.replace(before, '#include "rmx2121-layout.h"\n\n' + before)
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
        (source / SETUP).write_text(new.replace(anchor, setup), encoding="utf-8")
        shutil.copyfile(HERE / "fdt-measured-layout.h", source / INPUTS[1])
        if args.mode == "phone-usb-probe":
            shutil.copyfile(HERE / "usb-power-readout.h", source / usb_readout)
        subprocess.run([sys.executable, str(HERE / "fdt-measured-layout.py"),
                        "--mode", args.mode, "--model", str(args.model),
                        "--output", str(source / INPUTS[2])], check=True)

    actual = {path.as_posix(): sha256((source / path).read_bytes()).hexdigest() for path in inputs}
    report = {"mode": args.mode, "source_commit": SOURCE, "files": actual,
              "source_model_sha256": sha256(args.model.read_bytes()).hexdigest()}
    if args.verify_only:
        if json.loads(target.read_bytes()) != report:
            raise ValueError("measured layout source changed during construction")
    else:
        target.write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()
