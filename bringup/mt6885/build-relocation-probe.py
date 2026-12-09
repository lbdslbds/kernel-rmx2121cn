#!/usr/bin/env python3
"""Build a legacy-load ARM64 wrapper and a QEMU entry harness for the same Image."""
import argparse
import gzip
from hashlib import sha256
import json
from pathlib import Path
import struct
import subprocess
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
LOAD = 0x40080000
DEST = 0x40000000
PAGE = 4096
PREFIX = PAGE
FDT = 0x4bc80000
INITRD = 0x47c80000
RAMDISK_LIMIT = 0x48b22000


def align(value, boundary):
    return (value + boundary - 1) & -boundary


def require(ok, message):
    if not ok:
        raise ValueError(message)


def sha(data):
    return sha256(data).hexdigest()


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--image", required=True, type=Path)
    parser.add_argument("--manifest", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    args = parser.parse_args()
    manifest = json.loads(args.manifest.read_bytes())
    image = args.image.read_bytes()
    release = manifest["kernel_release"]
    expected = manifest["files"]["Image"]
    require(sha(image) == expected["sha256"] and len(image) == expected["bytes"], "Image does not match manifest")
    require(len(image) >= 64 and image[56:60] == b"ARMd", "Image is not arm64")
    offset, effective, flags = struct.unpack_from("<QQQ", image, 8)
    require((offset, flags) == (0, 0xa) and len(image) <= effective < 24 * 1024 * 1024,
            "expected a zero-offset 4 KiB ACK Image with a bounded effective size")
    require(LOAD - DEST == 0x80000 and DEST % (2 << 20) == 0, "bad legacy placement geometry")
    require(LOAD + PREFIX + align(effective, PAGE) < INITRD < RAMDISK_LIMIT < FDT,
            "relocation touches the old initrd or FDT")
    args.out.mkdir(parents=True, exist_ok=True)
    output = {}
    with TemporaryDirectory(prefix="rmx618-wrap-") as tmp:
        tmp = Path(tmp)
        padded = image.ljust(align(len(image), 8), b"\0")
        (tmp / "payload.bin").write_bytes(padded)
        (tmp / "payload.S").write_text(
            '.section .payload, "a", %progbits\n.incbin "payload.bin"\n', encoding="ascii")
        (tmp / "image.ld").write_text(
            """ENTRY(_start)
SECTIONS {
  . = 0;
  .entry : { entry.o(.text) }
  ASSERT(SIZEOF(.entry) <= 4096, "entry exceeds prefix page")
  . = 4096;
  payload_start = .;
  .payload : { *(.payload) }
  payload_end = .;
  .copy : { entry.o(.text.copy) }
  wrapped_memory_size = MAX(4096 + EFFECTIVE, ALIGN(., 4096));
  /DISCARD/ : { *(.comment) *(.note*) *(.eh_frame*) }
}
""", encoding="ascii")
        subprocess.run(["clang", "--target=aarch64-none-elf", "-c", "payload.S", "-o", "payload.o"],
                       check=True, cwd=tmp)

        def build(test_mode):
            options = ["-DRMX_QEMU_RELOCATION_TEST"] if test_mode else []
            subprocess.run(["clang", "--target=aarch64-none-elf", *options, "-c",
                            str(HERE / "relocate-entry.S"), "-o", "entry.o"], check=True, cwd=tmp)
            subprocess.run(["ld.lld", "--no-relax", "-T", "image.ld", "--defsym", f"EFFECTIVE={effective}",
                            "entry.o", "payload.o", "-o", "wrapped.elf"], check=True, cwd=tmp)
            subprocess.run(["llvm-objcopy", "-O", "binary", "wrapped.elf", "wrapped.bin"],
                           check=True, cwd=tmp)
            return (tmp / "wrapped.bin").read_bytes()

        wrapper, wrapper_qemu = build(False), build(True)
        for wrapped in (wrapper, wrapper_qemu):
            require(wrapped[56:60] == b"ARMd" and struct.unpack_from("<QQQ", wrapped, 8) ==
                    (LOAD - DEST, max(PREFIX + effective, align(len(wrapped), PAGE)), flags),
                    "wrapped ARM64 header differs from its layout")
            require(wrapped[PREFIX:PREFIX + len(padded)] == padded, "wrapped payload bytes changed")
            require(LOAD + PREFIX + len(padded) > DEST + len(padded),
                    "relocation copy stage could be overwritten")
        # QEMU direct boot can honor a payload's legacy text_offset differently
        # from LK. Use its aligned entry, copy the wrapper upward to the exact
        # measured load address, and let the wrapper move ACK back down.
        bounce = """	.section .text, "ax", %progbits
	.global _start
_start:
	b	vm_copy
	.long	0
	.quad	0
	.quad	HARNESS_SIZE
	.quad	0xa
	.quad	0
	.quad	0
	.quad	0
	.long	0x644d5241
	.long	0
vm_copy:
	adr	x4, wrapped
	ldr	x5, =WRAPPER_LOAD
	mov	x6, x5
	ldr	x7, =WRAPPER_LEN
	add	x4, x4, x7
	add	x5, x5, x7
1:
	ldr	x8, [x4, #-8]!
	str	x8, [x5, #-8]!
	cmp	x5, x6
	b.hi	1b
	dsb	sy
	ic	iallu
	dsb	sy
	isb
	br	x6
	.ltorg
	.balign 4096
wrapped:
	.incbin "qemu-wrapper.bin"
"""
        wrapper_qemu = wrapper_qemu.ljust(align(len(wrapper_qemu), 8), b"\0")
        (tmp / "qemu-wrapper.bin").write_bytes(wrapper_qemu)
        (tmp / "harness.S").write_text(bounce, encoding="ascii")
        subprocess.run(["clang", "--target=aarch64-none-elf", "-c", "harness.S",
                        f"-DWRAPPER_LOAD={LOAD}", f"-DWRAPPER_LEN={len(wrapper_qemu)}",
                        f"-DHARNESS_SIZE={align(PREFIX + len(wrapper_qemu), PAGE)}",
                        "-o", "harness.o"], check=True, cwd=tmp)
        subprocess.run(["llvm-objcopy", "-O", "binary", "--only-section=.text",
                        "harness.o", "qemu-harness.Image"], check=True, cwd=tmp)
        harness = (tmp / "qemu-harness.Image").read_bytes()
        require(harness[56:60] == b"ARMd" and harness[PREFIX:] == wrapper_qemu,
                "QEMU harness image does not contain the test wrapper")
    compressed = gzip.compress(wrapper, compresslevel=9, mtime=0)
    require(gzip.decompress(compressed) == wrapper, "gzip round-trip failed")
    for name, data in (("wrapped.Image", wrapper), ("wrapped.Image.gz", compressed),
                       ("qemu-harness.Image", harness)):
        (args.out / name).write_bytes(data)
        output[name] = {"bytes": len(data), "sha256": sha(data)}
    report = {
        "schema_version": 1, "ack": expected, "kernel_release": release,
        "legacy_load": hex(LOAD), "ack_relocated_entry": hex(DEST), "phone_fdt_guard": hex(FDT),
        "qemu_tests_same_copy_but_relaxes_fdt_pointer_to_alignment_check": True,
        "boot_img_generated": False, "phone_execution_verified": False, "files": output,
    }
    (args.out / "manifest.json").write_text(json.dumps(report, indent=2) + "\n", encoding="utf-8")
    print(json.dumps(report))


if __name__ == "__main__":
    main()
