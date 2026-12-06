# RMX2121CN 的 DTBO 与保留内存

首个 6.18 真机诊断方案拟沿用原厂 boot v2 的独立 base DT 表和原 DTBO 分区。既有 4.14 真机诊断已用这对输入启动，观察到 bootloader 选择 DTBO 第 5 项。新内核上机前仍需确认 LK 的 Image 装载规则、交付的 FDT 及内存状态。

2026-12-06 的云端运行通过。动态和固定布局各有 42 个无重叠的保留区，均启动诊断 PID 1。动态布局的 SSMR、CONSYS 和 GPS 起址与 4.14 真机记录不同，12 个分配与 6.18 模型一致。固定布局复现已经实测的 8 个起址，另外 4 个仍需上机核对。参见 [Actions 结果](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/47650953188) 和 [核验报告](../../reports/boot-contract-20261206.json)。

## 在 GitHub Actions 复现

运行 **RMX2121 DTBO and reserved memory - host and QEMU**。DTBO 作业用提取的 58 个外部符号、177 处引用、89 个 fragment 目标和 29 处状态变化重建结构测试输入，运行 `fdtoverlay`，检查各作用点与最终属性。缺少符号的最小 DT 是失败对照。公开输入只有这些关系和状态，不含设备树原件。精确原件在本地按哈希复核。参考 [AOSP DTBO 表格式](https://source.android.com/docs/core/architecture/dto/partitions)。

内存作业重新编译固定 ACK 6.18.33，校验源码差异、配置、Image 和页大小。旧分配模型按 4.14 的堆排序重放动态区，用每次已知的 Image、initrd 区间和 DT 表校准。ZMC 的 576 MiB CMA 后缀来自三次日志，作为模型输入。模型分别比较包含和省略 boot 头声明的 FDT 区间。结果相同只能说明对这两种输入不敏感。

QEMU 作业的 CPU、GIC、UART 等来自 `virt` 自身，内存范围和保留区来自设备证据。动态布局保留 12 个 `size` 请求，固定布局把它们写成 QEMU 专用的 `reg`。两种布局都核对 42 个 OF 区域的范围、标志和重叠，并检查 PID 1 的诊断日志。固定试验保留 ZMC 的完整 848 MiB；不迁移旧 CMA 的释放策略。四个尚未实测的起址仅是模型输出。

## 接机前准备好的 4.14 探针

在 **Reproduce RMX2121CN kernel 4.14** 中选择 `reserved_memory_probe`。该模式编译 [日志补丁](../../patches/reserved-memory-probe/0001-record-early-memory.patch)，只记录 LK 实际传来的 FDT 物理地址和大小、动态分配前后的 `memblock.memory/reserved` 表、方向、限制以及每个动态请求的原始区间。厂商回调照常执行，因此可用后态对照 ZMC 前缀释放。普通复现模式仍按原流程构建。[探针的云端编译](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/47648906176) 已通过。

探针用既有诊断 ramdisk 和原厂 base DT 表在本地封装。接机后一次采集即可导出 `RMX414_OF` 记录。把日志交给 `replay-memory.py --probe-log` 可逐项比较实测起址、前态重放和旧的历史记录。探针和旧快照只说明 4.14 路径；任何 6.18 设备布局都要保留固件所用区域，并另外核对 LK 装载、日志与看门狗。

固定 ACK 的 ARM64 `Image` 头中 `text_offset=0`。如果 LK 仍把它放在旧 boot 头指定的 `0x40080000`，镜像就不符合相对 2 MiB 对齐基址的装载要求。需要核对 LK 是否按新镜像头重新定位，不能把旧地址当成新内核实测值。参考 [ARM64 启动协议](https://docs.kernel.org/arch/arm64/booting.html)。
