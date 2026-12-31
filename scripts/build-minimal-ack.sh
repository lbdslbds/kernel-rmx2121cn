#!/usr/bin/env bash
# Experimental allnoconfig-derived ACK core. No device access or boot.img output.
set -euo pipefail
umask 022

project_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)"
inputs="$project_dir/bringup/minimal-core"
layout="${RMX_FDT_LAYOUT:-}"
gadget_lab="${RMX_USB_GADGET_LAB:-0}"
device="${RMX_USB_DEVICE:-0}"
ufs_lab="${RMX_UFS_LAB:-0}"
observe="${RMX_UFS_OBSERVE:-0}"
hci="${RMX_UFS_HCI_OBSERVE:-0}"
sdb="${RMX_UFS_SDB:-0}"
ro="${RMX_UFS_RO:-0}"
sim="${RMX_RO_SIM:-0}"
mtk="${RMX_UFS_MTK_PM:-0}"
cold="${RMX_UFS_COLD:-0}"
case "$cold:$mtk" in
  0:*|1:1) ;;
  *) echo 'Cold host setup requires the physical MT6885 reset build' >&2; exit 2 ;;
esac
case "$mtk:$ro:$sim:$device" in
  0:*|1:1:0:1) ;;
  *) echo 'Unexpected MT6885 UFS reset mode' >&2; exit 2 ;;
esac
case "$sim:$ro:$device:$gadget_lab:$ufs_lab:$layout" in
  0:*|1:0:0:1:0:) ;;
  *) echo 'The isolated PCI simulation may only use the USB gadget lab' >&2; exit 2 ;;
esac
case "$ro:$sdb:$hci" in
  0:*|1:0:1) ;;
  *) echo 'Read-only UFSHCD must run without the standalone reader and with both observers' >&2; exit 2 ;;
esac
case "$sdb:$hci" in
  0:*|1:1) ;;
  *) echo 'The dedicated reader requires a matching HCI observation' >&2; exit 2 ;;
esac
case "$hci:$observe" in
  0:*|1:1) ;;
  *) echo 'Host register observation requires the storage-disabled observer' >&2; exit 2 ;;
esac
case "$observe:$device:$ufs_lab" in
  0:*|1:1:0) ;;
  *) echo 'The optional UFS snapshot requires the phone USB build without storage' >&2; exit 2 ;;
esac
case "$ufs_lab:$gadget_lab:$device:$layout:${RMX_MIRROR_CONSOLE:-0}" in
  0:*) ;;
  1:1:0::0) ;;
  *) echo 'UFS lab requires the isolated virtual USB build and no phone options' >&2; exit 2 ;;
esac
if [[ "$device" == 1 && "$layout:$gadget_lab:${RMX_MIRROR_CONSOLE:-0}" != phone-usb-probe:0:1 ]]; then
  echo 'Device mode requires the mirrored phone build' >&2
  exit 2
fi
case "$layout" in
  "") artifact_root="$project_dir/artifacts/minimal-ack" ;;
  phone|qemu|phone-usb-probe) artifact_root="$project_dir/artifacts/minimal-ack-layout-$layout" ;;
  *) printf '%s\n' 'Invalid measured device-tree layout mode.' >&2; exit 2 ;;
esac
case "$gadget_lab:$layout" in
  0:*) ;;
  1:) artifact_root="$project_dir/artifacts/minimal-ack-usb-gadget" ;;
  *) printf '%s\n' 'The USB gadget lab uses its own QEMU build without a board FDT.' >&2; exit 2 ;;
esac
if [[ "$sim" == 1 ]]; then
  artifact_root="$project_dir/artifacts/minimal-ack-ro-sim"
elif [[ "$ufs_lab" == 1 ]]; then
  artifact_root="$project_dir/artifacts/minimal-ack-ufs-lab"
elif [[ "$ro" == 1 ]]; then
  artifact_root="$project_dir/artifacts/minimal-ack-ufs-ro"
elif [[ "$sdb" == 1 ]]; then
  artifact_root="$project_dir/artifacts/minimal-ack-ufs-sdb"
elif [[ "$hci" == 1 ]]; then
  artifact_root="$project_dir/artifacts/minimal-ack-ufs-host-ro"
elif [[ "$observe" == 1 ]]; then
  artifact_root="$project_dir/artifacts/minimal-ack-ufs-observe"
fi
diagnostics="$artifact_root/diagnostics"
kernel_outputs="$artifact_root/kernel"
if [[ -e "$diagnostics/build.log" || -e "$kernel_outputs/build-manifest.json" ]]; then
  printf '%s\n' 'Refusing to overwrite an earlier build; use a fresh checkout/output directory.' >&2
  exit 1
fi
mkdir -p "$diagnostics" "$kernel_outputs"
exec > >(tee "$diagnostics/build.log") 2>&1

finish() {
  local result=$?
  trap - EXIT
  printf '%s\n' "$result" > "$diagnostics/exit-code.txt"
  if [[ -n "${GITHUB_STEP_SUMMARY:-}" ]]; then
    {
      printf '### Minimal ACK ARM64 execution core\n\n'
      printf 'Build exit code: `%s`. **Not an Android kernel or RMX2121 flash image.**\n\n' "$result"
      printf 'This build does not test phone hardware, DT overlays, shared-memory contracts or persistent-log recovery.\n'
    } >> "$GITHUB_STEP_SUMMARY"
  fi
  exit "$result"
}
trap finish EXIT

cp "$inputs/minimal.config" "$diagnostics/requested.config"
cp "$inputs/target.json" "$diagnostics/target.json"
git -C "$project_dir" rev-parse HEAD > "$diagnostics/build-definitions-commit.txt"
uname -a > "$diagnostics/host.txt"
df -h >> "$diagnostics/host.txt"
dpkg-query -W -f='${Package}\t${Version}\n' > "$diagnostics/packages.txt"
for tool in clang ld.lld llvm-ar llvm-nm llvm-objcopy llvm-objdump llvm-readelf make; do
  command -v "$tool"
  "$tool" --version
  sha256sum "$(command -v "$tool")"
done > "$diagnostics/toolchain.txt"

source_revision="$(python3 - "$inputs/target.json" <<'PY'
import json, sys
t = json.load(open(sys.argv[1], encoding='utf-8'))
assert t['source_url'] == 'https://android.googlesource.com/kernel/common'
assert t['source_commit'] == '846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef'
assert t['source_patch_series'] == 'patches/minimal-ack/series.json'
assert t['not_for_flashing'] and not t['phone_test_allowed_by_this_workflow']
assert t['architecture'] == 'arm64' and t['page_size_bytes'] == 4096
print(t['source_commit'])
PY
)"
task_temp="$(mktemp -d "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/minimal-ack.XXXXXXXX")"
source_dir="$task_temp/common"
build_dir="$task_temp/out"
mkdir -p "$source_dir" "$build_dir"
git -C "$source_dir" init
git -C "$source_dir" remote add origin https://android.googlesource.com/kernel/common
git -C "$source_dir" -c protocol.version=2 fetch --no-tags --depth=1 origin "$source_revision"
git -C "$source_dir" checkout --detach FETCH_HEAD
[[ "$(git -C "$source_dir" rev-parse HEAD)" == "$source_revision" ]]
git -C "$source_dir" show -s --format=fuller HEAD > "$diagnostics/source-commit.txt"
git -C "$source_dir" rev-parse HEAD^{tree} > "$diagnostics/source-tree.txt"
git -C "$source_dir" status --porcelain > "$diagnostics/source-status-before.txt"
[[ ! -s "$diagnostics/source-status-before.txt" ]]
if [[ "$cold" == 1 ]]; then
  # Exercise the actual board adapters with fake MMIO and the very same
  # PMIC register headers. The executables stay outside the kernel tree.
  python3 "$project_dir/bringup/ufs/test-adapters.py" --ack-include "$source_dir/include" \
    --cc gcc --cc clang --sanitize
fi
python3 "$inputs/source-patches.py" --source "$source_dir" \
  --patches "$project_dir/patches/minimal-ack" --diagnostics "$diagnostics"
verify_flags=()
if [[ "$device" == 1 ]]; then
  verify_flags+=(--usb-device)
  phone_fragments=("$project_dir/bringup/usb-gadget/lab.config" "$project_dir/bringup/usb-gadget/phone.config")
  if [[ "$ro" == 1 ]]; then
    verify_flags+=(--ufs-ro)
    if [[ "$mtk" == 1 ]]; then
      verify_flags+=(--mtk-restart)
      if [[ "$cold" == 1 ]]; then
        verify_flags+=(--cold-host)
      fi
    fi
    phone_fragments+=("$project_dir/bringup/ufs/ro.config")
  fi
  bash "$source_dir/scripts/kconfig/merge_config.sh" -m -O "$task_temp" \
    "$diagnostics/requested.config" "${phone_fragments[@]}"
  cp "$task_temp/.config" "$diagnostics/requested.config"
fi
if [[ "$gadget_lab" == 1 ]]; then
  verify_flags+=(--usb-gadget-lab)
  fragments=("$project_dir/bringup/usb-gadget/lab.config")
  suffix="usb-gadget-lab"
  if [[ "$sim" == 1 ]]; then
    verify_flags+=(--ufs-ro --ro-sim)
    fragments+=("$project_dir/bringup/ufs/ro.config" "$project_dir/bringup/ufs/ro-sim.config")
    suffix=ro-sim
    ro_policy=("$project_dir/bringup/ufs/install-ro.py" "$source_dir" "$diagnostics/ro-inputs.json" --qemu)
    python3 "${ro_policy[@]}"
  fi
  if [[ "$ufs_lab" == 1 ]]; then
    verify_flags+=(--ufs-lab)
    fragments+=("$project_dir/bringup/ufs/lab.config")
    suffix="ufs-lab"
    policy=("$project_dir/bringup/ufs/install-media-policy.py" "$source_dir" "$diagnostics/ufs-policy.json")
    python3 "${policy[@]}"
  fi
  bash "$source_dir/scripts/kconfig/merge_config.sh" -m -O "$task_temp" \
    "$diagnostics/requested.config" "${fragments[@]}"
  sed 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-'"$suffix"'"/' \
    "$task_temp/.config" > "$diagnostics/requested.config"
fi
if [[ -n "$layout" ]]; then
  layout_model="$project_dir/artifacts/boot-contract/memory/model.json"
  layout_installer="$project_dir/bringup/mt6885/inject-fdt-layout.py"
  python3 "$layout_installer" --source "$source_dir" --mode "$layout" \
    --model "$layout_model" --diagnostics "$diagnostics"
  git -C "$source_dir" status --porcelain > "$diagnostics/source-status-with-layout.txt"
  sed -i 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-layout-'"$layout"'"/' "$diagnostics/requested.config"
  if [[ "$device" == 1 ]]; then
    sed -i 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-usb-device"/' "$diagnostics/requested.config"
    if [[ "$ro" == 1 ]]; then
      sed -i 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-ufs-ro"/' "$diagnostics/requested.config"
      ro_policy=("$project_dir/bringup/ufs/install-ro.py" "$source_dir" "$diagnostics/ro-inputs.json")
      if [[ "$mtk" == 1 ]]; then
        sed -i 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-ufs-mtk"/' "$diagnostics/requested.config"
        echo 'CONFIG_RMX_UFS_MTK_PM=y' >> "$diagnostics/requested.config"
        ro_policy+=(--mtk)
        if [[ "$cold" == 1 ]]; then
          sed -i 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-ufs-cold"/' "$diagnostics/requested.config"
          echo 'CONFIG_RMX_UFS_COLD=y' >> "$diagnostics/requested.config"
          ro_policy+=(--cold)
        fi
      fi
      python3 "${ro_policy[@]}"
    elif [[ "$sdb" == 1 ]]; then
      sed -i 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-ufs-sdb"/' "$diagnostics/requested.config"
    elif [[ "$hci" == 1 ]]; then
      sed -i 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-ufs-host-ro"/' "$diagnostics/requested.config"
    elif [[ "$observe" == 1 ]]; then
      sed -i 's/^CONFIG_LOCALVERSION=.*/CONFIG_LOCALVERSION="-rmx2121-ufs-observe"/' "$diagnostics/requested.config"
    fi
    bash "$project_dir/bringup/usb-gadget/build-fdt-check.sh" "$source_dir" "$diagnostics"
  fi
fi
cp "$source_dir/Makefile" "$diagnostics/kernel-Makefile"
cp "$source_dir/scripts/min-tool-version.sh" "$diagnostics/min-tool-version.sh"
python3 - "$source_dir/Makefile" <<'PY'
import pathlib, re, sys
text = pathlib.Path(sys.argv[1]).read_text()
version = '.'.join(re.search(r'^' + key + r'\s*=\s*(\d+)\s*$', text, re.M).group(1)
                   for key in ('VERSION', 'PATCHLEVEL', 'SUBLEVEL'))
assert version == '6.18.33', version
PY

export ARCH=arm64 LLVM=1 LLVM_IAS=1
export KBUILD_BUILD_USER=kernel-lab KBUILD_BUILD_HOST=github-actions KBUILD_BUILD_VERSION=1
export SOURCE_DATE_EPOCH="$(git -C "$source_dir" show -s --format=%ct HEAD)"
export KBUILD_BUILD_TIMESTAMP="$(git -C "$source_dir" show -s --format=%cD HEAD)"
# Explicit empty make-variable suppresses an unrequested SCM '+' suffix while
# retaining CONFIG_LOCALVERSION from the input fragment.
export LOCALVERSION=''
make_args=(-C "$source_dir" O="$build_dir" ARCH=arm64 LLVM=1 LLVM_IAS=1)
make "${make_args[@]}" defconfig
cp "$build_dir/.config" "$diagnostics/cpu-baseline-defconfig.config"
python3 "$inputs/preserve-cpu-defaults.py" --source "$source_dir" \
  --baseline "$diagnostics/cpu-baseline-defconfig.config" --requested "$diagnostics/requested.config" \
  --output-config "$diagnostics/effective-requested.config" --output-report "$diagnostics/cpu-default-policy.json"
make "${make_args[@]}" KCONFIG_ALLCONFIG="$diagnostics/effective-requested.config" allnoconfig
cp "$build_dir/.config" "$diagnostics/allnoconfig.config"
make "${make_args[@]}" olddefconfig
cp "$build_dir/.config" "$diagnostics/final.config"
python3 "$inputs/verify-config.py" --source "$source_dir" \
  --requested "$diagnostics/effective-requested.config" --config "$build_dir/.config" \
  --cpu-policy "$diagnostics/cpu-default-policy.json" --cpu-baseline "$diagnostics/cpu-baseline-defconfig.config" \
  "${verify_flags[@]}" --output "$diagnostics/config-verification.json"
diff -u "$diagnostics/allnoconfig.config" "$diagnostics/final.config" > "$diagnostics/olddefconfig.diff" || [[ $? -eq 1 ]]

make "${make_args[@]}" -j"${JOBS:-4}" Image Image.gz
# Make may refresh configuration; enforce the same requirements after compilation.
cmp "$build_dir/.config" "$diagnostics/final.config"
python3 "$inputs/verify-config.py" --source "$source_dir" \
  --requested "$diagnostics/effective-requested.config" --config "$build_dir/.config" \
  --cpu-policy "$diagnostics/cpu-default-policy.json" --cpu-baseline "$diagnostics/cpu-baseline-defconfig.config" \
  "${verify_flags[@]}" --output "$diagnostics/config-verification-after-build.json"
cp "$build_dir/arch/arm64/boot/Image" "$kernel_outputs/Image"
cp "$build_dir/arch/arm64/boot/Image.gz" "$kernel_outputs/Image.gz"
cp "$build_dir/System.map" "$kernel_outputs/System.map"
cp "$build_dir/.config" "$kernel_outputs/final.config"
cp "$build_dir/include/config/kernel.release" "$kernel_outputs/kernelrelease.txt"
git -C "$source_dir" status --porcelain > "$diagnostics/source-status-after.txt"
if [[ "$ufs_lab" == 1 ]]; then
  python3 "${policy[@]}" --verify-and-restore
fi
if [[ "$sim" == 1 ]]; then
  python3 "${ro_policy[@]}" --restore
fi
if [[ "$ro" == 1 ]]; then
  python3 "${ro_policy[@]}" --restore
  git -C "$source_dir" status --porcelain > "$diagnostics/source-status-after-ro.txt"
  cmp "$diagnostics/source-status-with-layout.txt" "$diagnostics/source-status-after-ro.txt"
fi
if [[ -n "$layout" ]]; then
  if [[ "$ro" != 1 ]]; then
    cmp "$diagnostics/source-status-with-layout.txt" "$diagnostics/source-status-after.txt"
  fi
  python3 "$layout_installer" --source "$source_dir" --mode "$layout" \
    --model "$layout_model" --diagnostics "$diagnostics" --verify-only
  git -C "$source_dir" show HEAD:arch/arm64/kernel/setup.c > "$source_dir/arch/arm64/kernel/setup.c"
  if [[ "${RMX_MIRROR_CONSOLE:-0}" == 1 ]]; then
    git -C "$source_dir" show HEAD:fs/pstore/ram.c > "$source_dir/fs/pstore/ram.c"
  fi
  if [[ "$device" == 1 ]]; then
    for file in drivers/usb/mtu3/{mtu3_plat,mtu3_core}.c drivers/phy/mediatek/phy-mtk-tphy.c drivers/watchdog/Makefile; do
      git -C "$source_dir" show "HEAD:$file" > "$source_dir/$file"
    done
    rm "$source_dir/arch/arm64/kernel/rmx2121-usb-device-fdt.h"
    rm "$source_dir/drivers/watchdog/rmx-inherited.c"
    if [[ "$observe" == 1 ]]; then
      rm "$source_dir/"arch/arm64/kernel/rmx2121-ufs-handoff-{fdt,readout,policy}.h
    fi
    if [[ "$hci" == 1 ]]; then
      rm "$source_dir/"arch/arm64/kernel/rmx2121-ufs-host-{readout,policy}.h
    fi
    if [[ "$ro" == 1 ]]; then
      rm "$source_dir/arch/arm64/kernel/ro-board.h"
      if [[ "$cold" == 1 ]]; then
        rm "$source_dir/arch/arm64/kernel/boot-origin.h"
        rm "$source_dir/arch/arm64/kernel/boot-port.h"
      fi
    fi
    if [[ "$sdb" == 1 ]]; then
      git -C "$source_dir" show HEAD:lib/crypto/Kconfig > "$source_dir/lib/crypto/Kconfig"
      rm "$source_dir/"arch/arm64/kernel/sdb-{command,engine,driver}.h
    fi
  fi
  rm "$source_dir/"arch/arm64/kernel/rmx2121-layout{,-data}.h
  if [[ "$layout" == phone-usb-probe ]]; then
    rm "$source_dir/arch/arm64/kernel/rmx2121-usb-power-readout.h"
  fi
  if [[ "$layout" == phone-usb-probe || ( "$layout" == qemu && "${RMX_MIRROR_CONSOLE:-0}" == 1 ) ]]; then
    rm "$source_dir/arch/arm64/kernel/rmx2121-usb-snapshot.h"
  fi
fi
python3 "$inputs/source-patches.py" --source "$source_dir" \
  --patches "$project_dir/patches/minimal-ack" --diagnostics "$diagnostics" --verify-only
cp "$inputs/target.json" "$kernel_outputs/target.json"
cat > "$kernel_outputs/DO-NOT-FLASH.txt" <<'EOF'
Experimental minimal ACK ARM64 core.
NOT an Android-compatible kernel. NOT a phone boot image. DO NOT FLASH.
The build manifest records the enabled footprint of this variant.
No phone testing is performed or authorized by this workflow.
EOF
python3 - "$kernel_outputs" "$diagnostics" "$layout" "$gadget_lab" "$device" "$ufs_lab" "$observe" "$hci" "$sdb" "$ro" "$sim" "$mtk" "$cold" <<'PY'
import gzip, hashlib, json, pathlib, re, struct, sys
out, diag = map(pathlib.Path, sys.argv[1:3])
layout = sys.argv[3]
gadget_lab = sys.argv[4] == '1'
target = json.loads((out / 'target.json').read_text())
release = (out / 'kernelrelease.txt').read_text().strip()
expected = f"6.18.33-rmx2121-layout-{layout}" if layout else target['expected_kernel_release']
if gadget_lab:
    expected = "6.18.33-rmx2121-usb-gadget-lab"
if sys.argv[5] == "1":
    expected = "6.18.33-rmx2121-usb-device"
if sys.argv[6] == "1":
    expected = "6.18.33-rmx2121-ufs-lab"
if sys.argv[7] == "1":
    expected = "6.18.33-rmx2121-ufs-observe"
if sys.argv[8] == "1":
    expected = "6.18.33-rmx2121-ufs-host-ro"
if sys.argv[9] == "1":
    expected = "6.18.33-rmx2121-ufs-sdb"
if sys.argv[10] == "1":
    expected = "6.18.33-rmx2121-ufs-ro"
if sys.argv[11] == "1":
    expected = "6.18.33-rmx2121-ro-sim"
restart = sys.argv[12] == "1"
if restart:
    expected = "6.18.33-rmx2121-ufs-mtk"
    assert 'CONFIG_RMX_UFS_MTK_PM=y' in (out / 'final.config').read_text().splitlines()
cold = sys.argv[13] == "1"
if cold:
    expected = "6.18.33-rmx2121-ufs-cold"
    assert restart and 'CONFIG_RMX_UFS_COLD=y' in (out / 'final.config').read_text().splitlines()
assert release == expected, release
image = (out / 'Image').read_bytes()
assert len(image) >= 64 and image[56:60] == b'ARMd'
flags = struct.unpack_from('<Q', image, 24)[0]
assert not (flags & 1) and ((flags >> 1) & 3) == 1
assert gzip.decompress((out / 'Image.gz').read_bytes()) == image
assert re.search(rb'Linux version ' + re.escape(release.encode()) + rb'\s', image)
files = {p.name: {'bytes': p.stat().st_size, 'sha256': hashlib.sha256(p.read_bytes()).hexdigest()}
         for p in sorted(out.iterdir()) if p.is_file()}
manifest = {'schema_version': 1, 'not_for_flashing': True, 'phone_boot_tested': False,
            'artifact_kind': 'experimental_minimal_ack_core', 'source_commit': target['source_commit'],
            'build_definitions_commit': (diag / 'build-definitions-commit.txt').read_text().strip(),
            'kernel_release': release, 'page_size_bytes': 4096,
            'final_config_sha256': files['final.config']['sha256'], 'files': files,
            'gzip_matches_Image': True, 'runtime_tested_by_builder': False,
            'source_pristine_before_patches': True,
            'source_patch_verification': json.loads((diag / 'source-patches-after-build.json').read_text()),
            'toolchain_policy': target['toolchain_policy']}
if layout:
    manifest['measured_fdt_layout'] = json.loads((diag / 'measured-fdt-inputs.json').read_text())
if sys.argv[10] == "1":
    assert manifest["measured_fdt_layout"]["ufs_ro_host"]
    assert not manifest["measured_fdt_layout"]["ufs_host_register_snapshot_only"]
    manifest.update(ufs_ro_host=True, physical_ufs_tested=False, block_scsi_stack_enabled=True,
                    inherited_link=not restart, storage_policy=json.loads((diag / "ro-inputs.json").read_bytes()))
    if restart:
        assert manifest["storage_policy"]["mtk_reset"] and not manifest["storage_policy"]["media_writes"]
        manifest.update(mtk_link_restart=True, runtime_pm_test=True)
        if cold:
            assert manifest["storage_policy"]["host_clock_cycle"] and manifest["storage_policy"]["mphy_reset"]
            manifest.update(cold_host_init=True, physical_power_cycle_tested=False)
elif sys.argv[9] == "1":
    assert manifest["measured_fdt_layout"]["ufs_bounded_polled_reader"]
    assert not manifest["measured_fdt_layout"]["ufs_host_register_snapshot_only"]
    manifest.update(ufs_prerequisite_snapshot_only=False, ufs_host_register_snapshot_only=False,
                    ufs_bounded_polled_reader=True, block_scsi_stack_enabled=False,
                    physical_ufs_tested=False, no_media_write_path=True)
elif sys.argv[8] == "1":
    assert manifest["measured_fdt_layout"]["ufs_host_register_snapshot_only"]
    assert not manifest["measured_fdt_layout"]["ufs_prerequisite_snapshot_only"]
    manifest.update(ufs_prerequisite_snapshot_only=False, ufs_host_register_snapshot_only=True,
                    storage_stack_enabled=False, physical_ufs_tested=False)
elif sys.argv[7] == "1":
    assert manifest["measured_fdt_layout"]["ufs_prerequisite_snapshot_only"]
    manifest.update(ufs_prerequisite_snapshot_only=True, physical_ufs_tested=False,
                    storage_stack_enabled=False)
if gadget_lab:
    manifest['usb_gadget_lab'] = True
if sys.argv[11] == "1":
    manifest.update(simulated_ro_host=True, physical_ufs_tested=False,
                    storage_policy=json.loads((diag / "ro-inputs.json").read_bytes()))
if sys.argv[6] == "1":
    manifest.update(ufs_lab=True, physical_ufs_tested=False, mediatek_ufs_link_only=True)
    manifest["ufs_submission_policy"] = json.loads((diag / "ufs-policy.json").read_bytes())
(out / 'build-manifest.json').write_text(json.dumps(manifest, indent=2) + '\n')
with (out / 'SHA256SUMS').open('w') as stream:
    for path in sorted(out.iterdir()):
        if path.is_file() and path.name != 'SHA256SUMS':
            stream.write(hashlib.sha256(path.read_bytes()).hexdigest() + '  ' + path.name + '\n')
print(json.dumps({'status': 'minimal_core_built', 'release': release, 'image': files['Image'],
                  'phone_boot_tested': False, 'not_for_flashing': True}))
PY
