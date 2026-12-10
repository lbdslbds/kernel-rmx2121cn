# RMX2121CN 的 DTBO 与保留内存

6.18 诊断镜像沿用原 boot v2 的独立基础 DT 表和原 DTBO 分区。2026-12-09 的 4.14 探针确认 LK 选择 DTBO 第 5 项，并把合并后的 FDT 交到 `0x4bc80000`。探针采集了动态分配前后的 memblock 表，12 个起址全部与旧分配器重放一致。实测 ZMC 使用 576 MiB 后缀，释放 272 MiB 前缀。探针结束后已恢复原 boot 并验证 Android 正常开机。[真机报告](../../reports/boot-memory-device-20261209.json)

固定 ACK 的 ARM64 `Image` 使用 `text_offset=0`，要求相对 2 MiB 对齐基址装载。诊断镜像的入口先核对 LK 交来的地址和 FDT，再把未改动的 ACK Image 从旧装载位置 `0x40080000` 下方搬到 `0x40000000` 执行。原 4.14 路径已实测旧地址。LK 为新载荷选择的地址需要实机验证。[ARM64 启动协议](https://docs.kernel.org/arch/arm64/booting.html)

## 在 GitHub Actions 复现

运行 **RMX2121 DTBO and reserved memory - host and QEMU**。DTBO 作业用提取的 58 个外部符号、177 处引用、89 个 fragment 目标和 29 处状态变化重建结构测试输入，运行 `fdtoverlay`，检查各作用点与最终属性。缺少符号的最小 DT 是失败对照。公开输入只有这些关系和状态，不含设备树原件。精确原件在本地按哈希复核。参考 [AOSP DTBO 表格式](https://source.android.com/docs/core/architecture/dto/partitions)。

内存作业重新编译固定 ACK 6.18.33，校验源码差异、配置、Image 和页大小。它用 4.14 的分配顺序重放动态区，将每次已知的 Image、initrd 区间和 DT 表用作输入，并要求从实测的 memblock 前态重放得到全部 12 个起址和匹配的 ZMC 释放边界。[公开测量数据](memblock-probe-20261209.txt)

QEMU 的 CPU、GIC 和 UART 来自 `virt`，内存范围和保留区来自设备实测。动态布局保留 12 个 `size` 请求，固定布局用实测的 `reg`。两种布局核对 42 个 OF 区域和 PID 1 日志，另用旧地址重跑固定布局，要求搬移前后保留区完全一致。动态 ACK 重新分配时，SSMR、DRAM rank 1、CONSYS 和 GPS 的起址与实测不同。

设备树适配器在 6.18 扫描设备树前核对 43 个保留内存节点的相关属性，将 12 个动态请求固定到实测地址，保留完整 848 MiB 的 ZMC，暂缓移植 4.14 的释放逻辑。适配器在内核内操作 FDT 副本。它将原 pstore 整段分成三个连续保留区，其中 `0x4d05f000–0x4d09f000` 用于 ramoops console。QEMU 作业核对转换后的 44 个启用区域、PID 1 和 ramoops 注册。真机版另行编译，检查实测的 FDT 地址、内存范围和 initrd 位置。[2026-12-10 的 Actions 与离线核验](../../reports/boot-memory-qemu-20261210.json)

同日首次真机诊断成功进入 PID 1。44 个启用区域的范围和 `no-map` 标志均与 QEMU 对得上。原 recovery 通过 `console-ramoops` 取回 6.18 的启动版本、8 核启动记录和 PID 1 记录。首轮在 `/dev/kmsg` 的第 10 条消息处触发限速，最后的等待标记未保存。修正后 QEMU 已验证这条标记进入带时间戳的内核日志。短时诊断结束后原 Android 已恢复正常启动。[6.18 真机报告](../../reports/device-ack618-20261210.json) · [日志回归](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48526822852)

## 复现 4.14 探针

在 **Reproduce RMX2121CN kernel 4.14** 中选择 `reserved_memory_probe`。该模式编译 [日志补丁](../../patches/reserved-memory-probe/0001-record-early-memory.patch)，只记录 LK 实际传来的 FDT 物理地址和大小、动态分配前后的 `memblock.memory/reserved` 表、方向、限制以及每个动态请求的原始区间。厂商回调照常执行，因此可用后态对照 ZMC 前缀释放。普通复现模式仍按原流程构建。[探针的云端编译](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/47648906176) 已通过。

用既有诊断 ramdisk 和原基础 DT 表在本地封装探针。实机启动后采集 `RMX414_OF` 记录，传给 `replay-memory.py --probe-log --require-probe-match` 对照实测起址、前态重放和历史记录。
