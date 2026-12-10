#!/usr/bin/env python3
"""Decode a single gated RMX2121 USB snapshot, without exporting the raw log."""
import argparse
import hashlib
import json
from pathlib import Path
import re


def decode(data):
    lines = re.findall(rb"rmx-usb-port: ([^\r\n]+)", data)
    fields = {}
    for line in lines:
        for key, value in re.findall(rb"([a-z0-9_]+)=(0x[0-9a-f]+|0)(?= |$)", line):
            key = key.decode("ascii")
            if key in fields:
                raise ValueError("Repeated USB observation: " + key)
            fields[key] = int(value, 0)
    required = set("id sub cap reset dev dev_rst sts1 sts2 otg u2 acr1 acr5 acr6 dtm0 dtm1 phya1".split())
    missing = required - fields.keys()
    if missing or fields["id"] != 0x20180724 or 0xffffffff in (fields["sts1"], fields["sts2"]):
        raise ValueError(f"Missing fields {sorted(missing)} or unexpected IPPC identity/status")
    f = fields

    def bit(key, shift):
        return bool(f[key] & (1 << shift))

    port = {
        "software_reset": bit("reset", 0), "device_reset": bit("dev_rst", 0),
        "device_power_down": bit("dev", 0), "ip_asleep": bit("sts1", 30),
        "sys125_reset_released": bit("sts1", 10), "ref_reset_released": bit("sts1", 8),
        "pll_stable": bit("sts1", 0), "usb2_mac_reset_released": bit("sts2", 0),
        "usb2_disabled": bit("u2", 0), "usb2_power_down": bit("u2", 1),
        "usb2_host_selected": bit("u2", 2), "otg_vbus_valid_bit": bit("otg", 9),
    }
    ready = (not any(port[k] for k in ("software_reset", "device_reset", "device_power_down",
                                      "ip_asleep", "usb2_disabled", "usb2_power_down", "usb2_host_selected"))
             and all(port[k] for k in ("sys125_reset_released", "ref_reset_released",
                                       "pll_stable", "usb2_mac_reset_released")))
    phy = {
        "vrt_ref": (f["acr1"] >> 12) & 7, "term_ref": (f["acr1"] >> 8) & 7,
        "hs_slew": (f["acr5"] >> 12) & 7, "rev6": (f["acr6"] >> 30) & 3,
        "bc11_switch": bit("acr6", 23), "uart_mode": (f["dtm0"] >> 30) & 3,
        "force_suspendm": bit("dtm0", 18), "suspendm": bit("dtm0", 3),
        "force_vbus_valid": bit("dtm1", 13), "vbus_valid_setting": bit("dtm1", 5),
        "session_end_setting": bit("dtm1", 4), "avalid_setting": bit("dtm1", 2),
        "phya_vusb10_on": bit("phya1", 29),
    }
    mac = None
    skipped = b"MAC skipped due to port, power or reset state" in lines
    if ready:
        if skipped or fields.keys() != required | {"epinfo", "power", "devctl"}:
            raise ValueError("Incomplete or contradictory MAC capture")
        mac = {"tx_endpoints": f["epinfo"] & 31, "rx_endpoints": (f["epinfo"] >> 8) & 31,
               "soft_connect": bit("power", 6), "high_speed_enabled": bit("power", 5),
               "session": bit("devctl", 0)}
    elif not skipped or fields.keys() != required:
        raise ValueError("Expected an explicit MAC skip with no MAC fields")
    return {"console_sha256": hashlib.sha256(data).hexdigest(),
            "registers": {k: hex(v) for k, v in sorted(fields.items())},
            "port": port, "phy": phy, "mac_read_gate_passed": ready, "mac": mac,
            "usb_enumeration_tested": False}


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("console", type=Path)
    args = parser.parse_args()
    print(json.dumps(decode(args.console.read_bytes()), indent=2))
