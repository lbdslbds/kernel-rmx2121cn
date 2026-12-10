#!/usr/bin/env python3
"""Check MT6885 resource ownership before enabling the ACK gadget driver."""
import argparse
import json
from pathlib import Path
import struct
import sys

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "mt6885"))
from fdt import read_fdt


def resources(node):
    names = node["reg-names"].removesuffix(b"\0").split(b"\0")
    regs = list(struct.iter_unpack(">QQ", node["reg"]))
    if len(names) != len(regs) or len(set(names)) != len(names):
        raise ValueError("Ambiguous named MMIO ranges")
    return dict(zip(names, regs))


def check(nodes):
    controller = nodes["/mtu3_0@11200000"]
    phy = nodes["/usb0phy@11e40000"]
    if nodes["/"]["#address-cells"] != struct.pack(">I", 2) or nodes["/"]["#size-cells"] != struct.pack(">I", 2):
        raise ValueError("Expected 64-bit root addresses and sizes")
    usb, banks = resources(controller), resources(phy)
    mac, length = usb[b"mac"]
    ippc, span = usb[b"ippc"]
    if (mac, length, ippc, span) != (0x11201000, 0x3000, 0x11203e00, 0x100):
        raise ValueError("Unexpected MT6885 controller layout")
    if banks[b"ippc"] != (ippc, span) or banks[b"sif_base"] != (0x11e40000, 0x10000):
        raise ValueError("Unexpected MT6885 PHY resources")
    if controller["phys"] != phy["phandle"] + struct.pack(">I", 0):
        raise ValueError("Expected port zero of the OEM PHY")
    if controller["interrupts"] != struct.pack(">III", 0, 96, 4):
        raise ValueError("Expected level-high SPI 96")
    # End the candidate MAC reservation at IPPC. Keep the unverified
    # trailing bytes unassigned. This only covers the diagnostic reads.
    offsets = (0xc10, 0x2404, 0x240c)
    if any(mac + offset + 4 > ippc for offset in offsets):
        raise ValueError("Candidate MAC range misses a diagnostic register")
    return dict(oem_mac_ippc_overlap_bytes=min(mac + length, ippc + span) - max(mac, ippc),
                phy_also_names_ippc=True, candidate_mac=[hex(mac), hex(ippc - mac)],
                single_ippc_owner=[hex(ippc), hex(span)],
                unassigned_tail_bytes=mac + length - (ippc + span),
                diagnostic_mac_offsets_covered=list(map(hex, offsets)),
                oem_interrupt_name=controller["interrupt-names"].rstrip(b"\0").decode(),
                has_vusb33_supply="vusb33-supply" in controller,
                complete_driver_access_checked=False, device_tree_changed=False)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("fdt", type=Path)
    print(json.dumps(check(read_fdt(parser.parse_args().fdt)[0]), indent=2))
