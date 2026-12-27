# ACK 6.18 启动与离线适配检查

2026-12-27，在 GitHub Actions 的 ARM64 虚拟机上验证 UFS、GPT、只读动态分区、EROFS、ext4 和认证 USB 数据传输。另编译了沿用 MTU3 和 TOPRGU 的交接观测版，关闭实际存储访问。适配范围和一次早期虚拟 USB 异常均见 [UFS 离线验证](ufs/README.md) 与 [复测报告](../reports/ufs-lab-20261227.json)。

2026-12-10，RMX2121CN 首次启动 ACK 6.18.33 到诊断 PID 1。实测 8 核启动、44 个保留内存区域与原 recovery 的 ramoops 回读；恢复后原 Android 正常开机。手机诊断 boot v2 在本地用原设备树表封装，GitHub 提供可复现的编译输入和验收记录。[真机结果](../reports/device-ack618-20261210.json) · [启动与内存适配](mt6885/BOOT_CONTRACT.md)

2026-10-31，另设的 [最小执行内核工作流](minimal-core/README.md) 已从固定 ACK 及两处明确记录的条件编译修复构建 `6.18.33-rmx2121-minimal-core`，并在 QEMU 启动诊断 PID 1，见 [核验结果](../reports/minimal-ack-20261031.json)。该工作流不依赖旧通用 Image 的下载，禁用了块存储、网络、USB 与模块；它用于缩小启动路径，不满足 Android 系统需求。

2026-10-30，[运行 40907518385](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/40907518385) 的两项检查均通过。设备树 DTC / dt-validate 没有诊断；7 个相关绑定均已载入，`mediatek,MT6885` 仍无机型绑定。完整绑定集中的无关 `firmware/gunyah-cma-mem.yaml` 因格式错误被工具忽略，此限制已记录。诊断程序在 ACK 6.18.33 / QEMU virt 中实际进入 PID 1 并到达空闲阶段。完整范围和下载核验见 [报告](../reports/bringup618-20261030.json)。

手动运行 **ACK 6.18 bring-up checks - NO phone image**，会并行执行两项检查：

1. **设备树**：DTC 编译已审查的 MT6885 草案，使用固定 ACK 提交 `846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef` 的绑定及 dtschema 2026.9 验证。校验器即便返回零，只要输出诊断也判失败。`-m` 的未匹配 compatible 另存日志；实际 `mediatek,MT6885` 尚无机型绑定覆盖，不能将通用规则通过称为完整平台支持或完整内核 `dtbs_check`。
2. **诊断程序**：Clang/LLD 编译无 libc 的 ARM64 `/init` 两次并检查一致性，封装确定性 newc/gzip。下载已核验的 [ACK 6.18.33 构建](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/40206193209)，同时核对 Actions 提交、构建证据和预期 Image 哈希，在 QEMU `virt` 中运行。要求 PID 1、proc/sysfs 挂载、uname、静态设备节点回退和空闲阶段标识齐全，并在到达后继续观察五秒，无已检查的 panic/Oops/BUG。

模拟器没有连接手机、块存储或网卡，不传入 MT6885 草案 DTB。它证明的范围仅为这一通用内核下的诊断程序执行；QEMU 的 UART、PSCI、内存和中断控制器不能代表手机硬件。

Actions 产物保存 14 天。诊断程序构建记录编译器/链接器版本与哈希，设备树检查记录工具版本、Python 包快照和绑定归档哈希。Ubuntu 软件包与 Python 传递依赖未完全锁定；重复运行的工具版本不保证相同。旧 ACK 构建产物过期后，本工作流会明确失败，须重新构建并重新核验其来源与哈希，不自动换成最新未验证内核。

真机已完成 [TOPRGU 续期和认证诊断 ADB](mt6885/WATCHDOG.md)。[UFS 离线验证](ufs/README.md)将 MT6885 时钟与供电观测同虚拟存储实验分开。实机 UFS、固件内存消费者、协处理器驱动和完整 Android 启动仍需逐项验收。[移植计划](../PORTING.md)
