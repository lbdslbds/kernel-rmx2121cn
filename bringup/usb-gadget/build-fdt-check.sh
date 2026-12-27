#!/bin/bash
# Cross-build a host check of the same FDT transformation. The captured
# phone tree stays local. Only the MMIO probes are stubbed on this host.
set -euo pipefail
src=$1
out=$2
tmp=$(mktemp -d)
mkdir -p "$tmp/linux" "$tmp/dt-bindings/phy"
cp "$src/include/dt-bindings/phy/phy.h" "$tmp/dt-bindings/phy/"
cp "$src/arch/arm64/kernel/"rmx2121-{layout-data,usb-device-fdt}.h "$tmp/"
cp "$src/arch/arm64/kernel/rmx2121-layout.h" "$tmp/fdt-measured-layout.h"
flags=()
if [[ "${RMX_UFS_OBSERVE:-0}" == 1 ]]; then
  cp "$src/arch/arm64/kernel/rmx2121-ufs-handoff-fdt.h" "$tmp/"
  flags+=(-DRMX_UFS_OBSERVE=1)
fi
touch "$tmp/rmx2121-usb-snapshot.h" "$tmp/rmx2121-usb-power-readout.h"
echo '#include <libfdt.h>' > "$tmp/linux/libfdt.h"
printf '#define SZ_4K 4096\n#define SZ_512K 524288\n' > "$tmp/linux/sizes.h"
lib="$src/scripts/dtc/libfdt"
sources=("$(dirname "$0")/check-phone-fdt.c"
         "$lib"/{fdt,fdt_ro,fdt_rw,fdt_sw,fdt_wip,fdt_strerror}.c)
cc -O2 "${flags[@]}" -I"$tmp" -I"$lib" "${sources[@]}" -o "$tmp/check"
"$tmp/check" --self-test
if [[ "${RMX_UFS_OBSERVE:-0}" == 1 ]]; then
  extra=()
  if [[ "${RMX_UFS_HCI_OBSERVE:-0}" == 1 ]]; then extra+=(--hci); fi
  python3 -B "$(dirname "$0")/../ufs/check_handoff.py" --checker "$tmp/check" --synthetic "${extra[@]}"
fi
x86_64-w64-mingw32-gcc -O2 -static "${flags[@]}" -I"$tmp" -I"$lib" \
  "${sources[@]}" -o "$out/check-phone-fdt.exe"
