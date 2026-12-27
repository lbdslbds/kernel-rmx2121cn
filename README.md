# realme X7 Pro RMX2121CN kernel work

公开的内核源码构建与移植工程。已用 GitHub Actions 编译 realme 官方 Android S / Linux 4.14.186，并完成真机最小诊断启动；移植目标为 Android 17 对应的 ACK `android17-6.18`。

## 已完成的验证

2026-12-27，**ACK 6.18.33 在 QEMU 从虚拟 UFS 只读挂载 EROFS 和 ext4，并通过认证 ADB 传回完整文件**。早期发生一次虚拟 USB 内核异常，原因仍待确认。随后使用同一实验内核做了 6 轮共 143 次冷启动，全部通过认证 Shell 检查。47 次包含 Android 动态分区。控制器累计记录 13,052 条介质读取命令，介质写入为零。MT6885 观测版仍关闭存储驱动。未验证真机 UFS 或完整 Android 启动。[测试报告](reports/ufs-lab-20261227.json) · [验证方法](bringup/ufs/README.md) · [最新复测](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52108213971)

2026-12-10，**接管固件看门狗后，真机诊断 ADB 通过连续连接测试**。固件已开启 TOPRGU，单阶段超时为 30 秒。ACK 每 15 秒续期，原模式和超时设置保持不变。同一连接连续观察 305 秒，包含约 89 秒的 Shell 空闲期，随后一条 70 秒命令正常完成。最后复测时手机已运行超过 400 秒，原先约 48 秒一次的重启未再出现。按键返回后未取回持久日志，结果依据重启前的实时记录。原 Android 17 已恢复。[真机报告](reports/device-watchdog-20261210.json) · [看门狗接管与复测](bringup/mt6885/WATCHDOG.md) · [云端构建](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48563494744)

2026-12-10，**ACK 6.18.33 已在 RMX2121CN 真机完成 USB 2.0 高速枚举，并打通认证诊断 ADB Shell**。手机端确认 T-PHY 和 MTU3 已绑定，Windows 使用 WinUSB。Shell 以 UID 2000 运行，串行复测的 20 份 8192 字节数据全部匹配。这个早期版本约每 48 秒重启一次。完整 Android 和长期连接仍待验证。两轮均已恢复原 boot，最后确认 Android 17 正常启动。[真机实测](reports/device-usb-adb-20261210.json) · [接入说明和限制](bringup/usb-gadget/DEVICE.md) · [内核构建](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48555776526)

2026-12-10，**首次从真机恢复完整的 USB 端口快照**。调整双控制台布局后，原 recovery 导出一份 240 KiB 日志。63 份记录均有损坏，按位表决恢复的 19 个寄存器值通过 CRC32 和独立复核。MTU3 报告收发端点各 8 个。采样时 PHY 强制挂起，设备软连接关闭。这轮只读取了固件交接状态。测试后原 boot、dtbo、vbmeta 和 recovery 回读均匹配，原 Android 17 已完成启动。[真机实测](reports/device-usb-pad-20261210.json) · [日志恢复与驱动接入](bringup/usb-gadget/README.md)

2026-12-10，**ACK 6.18.33 首次在 RMX2121CN 启动至诊断 PID 1**。8 个 CPU 启动，12 个动态保留区与 4.14 实测地址一致，44 个启用区域与 QEMU 的范围和 `no-map` 标志一致。原 recovery 成功取回 ramoops。测试后原 boot 完整读回一致，Android 17 正常开机。6.18 的 Android 启动和外设驱动是后续工作。[真机报告](reports/device-ack618-20261210.json) · [云端和离线报告](reports/boot-memory-qemu-20261210.json)

6.18 真机已通过 PMIF v3 通信自检，识别到 MT6359P。两路 USB 时钟和 PMIC AP 时钟已开启，VUSB、VA09 的使能监视位均为 1。测试后已恢复原 boot，Android 17 正常开机。QEMU 已通过 USB 2.0 高速枚举及 FunctionFS 双向传输。[PMIF 真机报告](reports/device-pmif-20261210.json) · [USB 适配记录](bringup/usb-gadget/README.md) · [云端 USB 回归](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48530987403)

2026-12-09，4.14 探针在 RMX2121CN 确认了 DTBO 第 5 项、LK 交付 FDT 的物理起址和 12 个动态保留内存的实际地址。探针结束后恢复原 boot，Android 17 正常启动。6.18 诊断适配沿用原基础 DT 表和 DTBO，以实测地址固定保留区。[真机报告](reports/boot-memory-device-20261209.json) · [接入说明](bringup/mt6885/BOOT_CONTRACT.md)

2026-12-06，旧 DTBO 第 5 项的 58 个符号、177 处引用已在 GitHub Actions 校验，并在本地用原厂输入复核了完整合并。ACK 6.18 的动态与固定内存布局各保留 42 个无重叠区域，均在 QEMU 启动诊断 PID 1。4.14 内存探针已在云端编译，供下次真机核验其余 4 个起址。见 [本轮报告](reports/boot-contract-20261206.json) 和 [接入说明](bringup/mt6885/BOOT_CONTRACT.md)。

2026-10-31，包含八模块配套签名密钥的 run5 **4.14.186 内核再次通过真机最小诊断启动**。唯一内核日志标记经 bootloader 返回原 recovery 后成功取回；原 boot 已恢复，Android 17 正常开机。模块仍未加载，6.18 仍未在手机启动，详见 [本次实机报告](DEVICE_TEST_20261031.md)。另已确认旧 DTBO 需要的 58 个外部符号在最小 ACK 草案中缺失，这是下一步必须解决的 [启动接入阻断](reports/bootloader-dt-20261031.json)。

同日新增的 **6.18.33 最小执行内核已编译并在 QEMU 启动至诊断 PID 1**：[成功运行](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/41166304335)。`Image` 为 3,975,176 字节，保留 CPU 修复和日志功能，关闭块存储、网络、USB、模块及厂商驱动；固定 ACK 上的两处条件编译修复有完整补丁与摘要核验。这是独立实验配置，不是 Android 可用内核或手机镜像，详见 [产物核验](reports/minimal-ack-20261031.json) 和 [构建说明](bringup/minimal-core/README.md)。

动态保留内存也已进一步核对：8 个实际起址在三次 4.14 启动中一致，但旧 ZMC 会释放请求区中的 272 MiB，最小 ACK 不会执行该厂商回调，且两版分配顺序不同。保留原设备树仍需解决这些内存约定，见 [证据与缺口](reports/reserved-memory-contract-20261031.json)。

2026-10-28，源码重编的 **4.14.186 在 RMX2121CN 上启动到 root ADB，8 个 CPU 在线**。运行 config 与编译产物一致，诊断环境没有挂载块设备文件系统或加载外部模块。测试后恢复原 boot 并验证原 Android 17 正常启动。此次为约 40 秒日志覆盖的最小诊断验证，尚未验证完整 Android、厂商模块和长期稳定性；详情见 [实机报告](DEVICE_TEST_20261028.md)。

[4.14.186 构建 #2](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/40205461469) 已成功。产出 `Image`、15,400,133 字节的 `Image.gz-dtb`、基础 DTB、符号表、调试内核与 5 个可构建模块；下载后校验 SHA-256，并确认 gzip 载荷等于单独 `Image`、附加 DTB 等于归档中的 `mediatek/mt6885.dtb`。详见 [验证报告](reports/kernel414-verified-build.json)。

[Android 17 / 6.18.33 通用 ACK 构建](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/40206193209) 也已编译成功。下载后确认 ARM64 镜像头与配置均为 4 KiB 页，8 个文件的 SHA-256 全部一致，gzip 载荷等于原始 `Image`；原始镜像 43,600,384 字节。详见 [6.18 验证报告](reports/android17-verified-build.json) 和包含 58 个项目提交的 [完整源码快照](reports/android17-resolved-manifest.xml)。这不是 RMX2121 机型内核，尚未移植或验证真机启动。

Kleaf 默认未启用 stamp，因此该镜像 banner 含 `maybe-dirty` 和 1970 时间戳；这不是检测到源码修改的结论，见 [固定 Kleaf 实现](https://android.googlesource.com/kernel/build/+/38e2a76ecb0257fe1f27b0078cd9169191601ec7/kleaf/impl/stamp.bzl)。实际源码与构建提交以诊断文件和 resolved manifest 为准。本次通用产物未收集重命名后的 `kernel_aarch64_Module.symvers`，脚本已补充后续构建的收集规则；本次报告不包含 6.18 模块 ABI 校验。

4.14 云端结果不包含完整项目 DTBO；实机诊断保留了原 boot 的独立 DT table 组件与原 dtbo 分区。内核 banner 的构建时间是脚本固定的源码提交时间，不是云端任务实际执行时间。

`olddefconfig` 没有禁用或改变任何既有启用项；新增 `CONFIG_F2FS_BD_STAT=y`，并移除 10 条原先未启用且该源码没有定义的配置记录。完整差异保存在 Actions 产物 `config.diff`。

早期构建 #2 未包含 vendor 的 9 个厂商模块，涉及无线、GPS、FPSGO 和 MET。旧模块与该内核的离线比较共 1276 项版本化导入：1162 匹配，`conninfra.ko` 的 3 个 `alarm_*` 符号 CRC 不匹配，111 项在内核符号表中缺少但能找到其他 vendor 模块中的可能提供者。后者尚未核对旧提供者 CRC，不能当作 111 个缺失内核 API。正常模块版本校验会拒绝上述 CRC 不匹配的旧 `conninfra.ko`；不能直接宣称旧模块可复用。见 [完整 CRC 报告](reports/vendor-module-crc-comparison.json) 与 [模块缺口记录](reports/vendor-module-gap.json)。

公开源码中的 **8 个外部模块已全部编译并通过离线核验**：[构建 #5](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/40710293358) 的哈希、同轮证书签名、依赖与 1206 项版本化导入 CRC 全部通过，见 [验证报告](reports/external-modules-run5-verification.json)。模块必须配套本轮内核，尚未实际加载。原厂 `fpsgo.ko` 所用的 `fpsgo_cus` 源码仍未找到；MET 部分功能未启用，不代表完整原厂功能等价。入口、参数依据及签名要求见 [外部模块调查](EXTERNAL_MODULES.md)。`OPLUS_F2FS_DEBUG` 的原厂环境变量值也尚未核实。

6.18 已加入经实机证据核对的 [最小设备树草案](bringup/mt6885/README.md) 和 [ARM64 诊断 initramfs](bringup/minimal-initramfs/README.md)。[2026-10-30 检查](reports/bringup618-20261030.json) 已通过设备树通用绑定校验，并在通用 ACK 6.18.33 / QEMU 中执行诊断程序至 PID 1 等待阶段；模拟器使用自身设备树，不模拟 RMX2121 硬件。结果与未解决的启动条件见 [bringup 检查说明](bringup/README.md)。

## 当前边界

- 4.14 工作流使用 RMX2121CN 导出的完整内核配置，项目号 20601，内核平台 MT6885、Android 工程 k6889v1_64。
- 固定官方源码提交及与原厂日志一致的 Android Clang r383902 / build 6443078 和 AOSP GCC binutils。参考 `sources.lock.json`。
- 保留官方发布的 `nativefeatures.mk`、`OplusKernelEnvConfig.mk`，记录 `olddefconfig` 前后的差异。
- `patches/` 记录最小编译修复：修正 MTK6889 充电头文件中多余的 `kernel-4.14/` 路径组件，并将 WFD 中未声明的 `debug()` 改为已有驱动日志接口，不关闭驱动。每次构建都会附带实际应用的补丁。
- 构建产物仅用于验证和后续本地封装，不生成可直接刷写的 boot.img。编译成功不等于原厂二进制一致、不等于手机可启动。
- 现有移植系统曾对预编译 4.14 内核做 BPF/bpffs/LPM 二进制修补，这些补丁不包含在本官方源码基线里。
- 通用 ACK 工作流检查基线构建环境。机型诊断、虚拟 UFS 和硬件适配分别验证，各自的覆盖范围见上方报告。

## 运行

在 Actions 选择 **Reproduce RMX2121CN kernel 4.14**，手动运行。工作流只在 `workflow_dispatch` 时执行，权限为 `contents: read`。

6.18 选择 **Android 17 ACK 6.18 baseline - NOT for flashing**。完整机型移植步骤、可复用上游框架和验收条件见 [PORTING.md](PORTING.md)。

最小执行内核选择 **Minimal ACK 6.18 execution core - QEMU only**。它从固定源码编译自身的 `Image`，随后构建诊断 initramfs 并运行 QEMU，不依赖早期通用内核的 Actions 产物。

UFS 实验先运行 **ARM64 UFS and USB lab kernel**，再把成功运行编号作为 `kernel_run` 传给 **QEMU UFS read-only and authenticated ADB**。单独的 **MT6885 UFS handoff observation build** 只编译观测版和同源检查器。[复核步骤](bringup/ufs/README.md)

产物保留 14 天。4.14 产物包含日志、输入/实际配置及差异、源码与工具链引用、下载校验、内核映像、符号和可构建模块；6.18 分别上传 diagnostics 和 generic 两个产物，包含依赖快照、最终配置及通用映像。失败时也上传已经收集到的诊断材料。

下载 6.18 的 diagnostics 与 generic 两个产物后，可运行以下离线检查；`--expected-build-commit` 应取自对应 Actions 运行的 `headSha`，预期 target 应取自该提交的 `targets/android17.json`。

```bash
python3 scripts/verify-android17-artifacts.py DIAGNOSTICS_DIR GENERIC_DIR \
  --run-url https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/40206193209 \
  --expected-build-commit af6bf3a3af2a1fb77fcc43aa0c5ad2a6ff2beaff \
  --output verification.json
```

检查只验证下载内容、配置、版本与指定构建输入的一致性，不执行内核或模块。脚本不访问 GitHub，运行状态与提交来源须通过 Actions 单独核对。

## 验收顺序

1. 官方 4.14.186 编译及硬件配置核验。
2. 本地审核 boot v2 打包、DTB/DTBO、模块 ABI 和回退材料，再独立安排设备测试。
3. 在 6.18 上迁移最小启动、USB/UFS、显示触摸、电源管理和 Android/vendor 接口。

本仓库仅包含构建输入与技术配置，不包含用户数据、设备序列号、分区备份或签名私钥。上游内核和工具链遵循各自许可证；完整源码引用在锁定文件中。
