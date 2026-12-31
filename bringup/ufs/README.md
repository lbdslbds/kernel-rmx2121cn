# RMX2121CN 的 UFS 初始化与只读验证

## MT6885 供电、时钟和 M-PHY 诊断内核

[ufs-ro.yml](../../.github/workflows/ufs-ro.yml) 的 `cold=true` 选项包含主机重建和运行时电源管理路径。它生成单独的 `6.18.33-rmx2121-ufs-cold` 内核。生成 boot 还需要本地校验的原机启动封装、带认证的 RAM 用户空间及一次性只读计划。工作流不接收这些文件。旧版 QEMU 和交接观测数据保留在下方。

| 实现 | 验证点 |
| --- | --- |
| [板级准入](ro-board.h) 与[开机原因](boot-origin.h) | 解析已通过布局验证的 FDT，保留有限的原因枚举。原因只用于记录。交给 Linux 的命令行仍由固定配置生成。 |
| [USB 冷启动](boot-port.h) 与[驱动接入](../mt6885/mtu3-cold.patch) | 仅对已观测的 IPPC 复位与 PHY 状态，在确认时钟、供电及连续两次 CHRDET 后允许设备模式探测。MTU3 启动后复查时钟、复位和端点，再开放 UFS。保留已有的设备模式交接路径。 |
| [供电](mt6885-platform.h) | 通过 SWINF2 检查 MT6359P 版本、VM_MODE、四路 LDO 的软件请求、实际使能、PG、过流、OP_EN 和 OP_CFG。只为已关闭且受软件独占控制的 VA12、VUFS、VEMC 配置此板固定的选择码，再逐路上电。 |
| [父时钟和频率计](mt6885-power.h) | 已隔离的主机可以直接选 MAINPLL/12。仍在运行的 HCI 先用原时钟停止。复位时用 CKGEN 51 对比 26 MHz 过渡时钟与分频后的工作频率。共享 PLL 保持原频率。 |
| [主机复位](mtk-link.h) 与[双通道配置](mt6885-phy.h) | 停止旧列表、关闭 HCE、保持器件复位。断开 UFS 分支时钟，切换父源，检查 HCI、UniPro 和 M-PHY 复位状态。恢复时钟后利用复位后读到的校准输入计算 TX，配置 RX 和 EQ，逐项回读再建链。 |
| [受限初始化](mtk-mgmt.h) 与[读请求过滤](ro-policy.h) | 控制器管理命令、LUN、操作码、方向和读取范围均有限制。挂载和整卷读取后清理 device-mapper 映射并停止队列。 |

**观测含义**　`/sys/kernel/rmx_origin` 中 1 代表 PowerKey，2 代表 reboot，3 代表 rtc，4 代表 usb，5 代表 charger，0 代表无法唯一识别。`/sys/kernel/rmx_cold` 中 `initial`、`after_reset`、`final` 分别表示复位之前、复位之后和重新配置后的 22 位匹配图。`changed` 表示写前后的差异，`verified` 表示写后回读匹配。`pm_write=0` 表示没有使能过 LDO，`pll_start=0` 表示没有启动过已关闭的 MSDCPLL。启动原因、控制器复位和供电轨是否曾经断电需要分别判断。

诊断版依赖已可用的 PMIF、外部供电和共享 VA09，以及 MTK 的器件复位和参考时钟通知服务。仅支持指定的板级配置与 USB 诊断路径。成功读到 EROFS 不能证明 Android 用户空间兼容，也不能证明 LK 从未使用 UFS。

**供电边界**　仅允许在 HCI 从未被观测、UFS 分支全门控、软件请求和 DA、PG 同时为关、无过流和硬件请求时改写缺失电源的选择码。VA12、VUFS、VEMC 的目标分别为 1.2 V、1.8 V、2.5 V，按此顺序等待至少 960、1920、240 微秒，再核对各路状态。VEMC 仅处理 VM_MODE=1 的有效 ELR，操作后关回写保护。禁止关断电源、调整带电轨、改变外部 PMIC 或共享 VA09。只读属性 `/sys/kernel/rmx_bias` 中的 `program`、`confirmed` 和 `settled` 分别代表计划修正、已回读选择码和已上电稳定的位图。位 0 至 3 依次代表 VEMC、VUFS、VA12 和 VA09。

**时钟判据**　`/sys/kernel/rmx_source` 保留 MAINPLL 状态、分频计算、潜在 MSDCPLL 消费者和频率计结果。选择值 6 代表 MSDCPLL/2，4 代表 MAINPLL/12。先解除 TOPCKGEN 的 PDN，在下游分支继续门控、复位仍有效时提交 UPDATE。只有实测值与计算值相差不超过 2% 才能继续。计数按 26 MHz 参考、1024 个周期和四分频换算。忙时不占用计数器，退出时恢复调试选择、分频及控制寄存器。频率计无法证明模拟锁相环的抖动指标。

以下测试在普通开发机上使用模拟寄存器，覆盖错误读回、写入被丢弃、参考时钟恢复和链路建立失败。PCI QEMU 另行覆盖通用队列和文件系统流程。

```sh
out=$(mktemp -d) || exit 1
for unit in handoff host ro mtk mphy cold
do
    cc -std=c11 -Wall -Wextra -Werror -O2 "bringup/ufs/test-$unit.c" -o "$out/test-$unit" || exit 1
    "$out/test-$unit" || exit 1
done
```

使用同一版 ACK 的寄存器头文件，可以运行[板级联合测试](test-adapters.py)。`cold=true` 的内核构建在修改 ACK 树之前自动执行这一检查。测试只用内存模拟硬件，覆盖缺少供电、分支门控、PLL 关闭和 USB 控制器复位。测试不需要手机或分区镜像。

```sh
python3 bringup/ufs/test-adapters.py --ack-include "$ACK/include" --cc gcc --cc clang --sanitize
```

[板级测试](test-board-adapter.c)在 240 种起始状态下执行交接观测、准入、时钟和供电恢复、M-PHY 配置、建链、四次 Hibern8 及状态导出。它还在首次可读取主机时注入意外状态，并逐次注入 PMIF 读失败。[USB 测试](test-port-adapter.c)核对已上电路径、125 种插线延迟及错误状态。三个构建的输出摘要必须相同。真实电压、时钟锁定、固件服务、中断和整卷读出仍需在设备上验证。

另外两组板级测试分别覆盖 MAINPLL 接管及断电时丢失选择码。各含 112 种 MSDCPLL 未编程的隔离状态。模拟器独立保存 CLK_CFG 和实际频率计输入，能注入选择值正确但输出仍为 26 MHz 的故障。供电测试覆盖顺序、保护窗口、写入丢失、硬件占用、带电配置拒绝及 PG 超时。

## 2026-12-27 的离线验证记录

采用同一份 [实验内核](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52104827598) 的六轮复测合计 143 次冷启动，均通过认证 Shell。控制器追踪累计 13,052 条介质读取命令，没有介质写入。每一轮都在同一连接空闲 60 秒后复查。47 次启动检查了分段线性映射和两个只读挂载。[第一次整文件传输](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52107914094) 和 [独立复测](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52108213971) 各通过同一条认证连接传回 10,846,208 字节，接收端与生成端的两个文件摘要分别相同。

| 复测 | 启动次数 | 新增覆盖 |
| --- | ---: | --- |
| [第一轮](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52105970572)、[第二轮](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52106407700) | 22 + 22 | GPT 损坏和恢复对照、LUN 顺序、分段动态分区、两种 TCG 执行模式 |
| [第三轮](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52106951731) | 24 | 稀疏高编号分区、共享数据块、LZ4 配置和超级块校验 |
| [第四轮](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52107477475) | 25 | 密集分区表、别名冲突检查、保存可重算的合成事件 |
| [第五轮](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52107914094)、[第六轮](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52108213971) | 25 + 25 | 全零磁盘 GUID、二进制文件接收校验，最后一轮在上传前复核结果 |

上述合计只包括早期虚拟 USB 异常后的六轮完整复测。[机器可读报告](../../reports/ufs-lab-20261227.json)保留每次提交、产物摘要和此前的问题。真机 MT6885 存储未测试。

## 两个内核的边界

| 工作流 | 用途 | 验证范围 |
| --- | --- | --- |
| [ufs-observe.yml](../../.github/workflows/ufs-observe.yml) | 编译 `6.18.33-rmx2121-ufs-observe` 和同源 libfdt 检查程序 | 沿用 USB、TOPRGU 和保留内存适配。关闭 PCI、块设备、SCSI、UFSHCD 和 UFS M-PHY |
| [ufs-lab-kernel.yml](../../.github/workflows/ufs-lab-kernel.yml) | 编译 `6.18.33-rmx2121-ufs-lab` | 为 QEMU virt 链接 PCI UFS、SCSI、GPT、设备映射器、EROFS、ext4 和虚拟 USB 控制器。MediaTek host、UFS M-PHY 只验证链接 |
| [ufs-lab.yml](../../.github/workflows/ufs-lab.yml) | 运行实验内核与原有诊断 PID 1 | 输入上一行已成功的 `kernel_run`。核对仓库、工作流、提交祖先、构建文件差异、产物哈希和配置后，在 ARM64 运行模拟测试 |

两个内核均固定到 [Android common 6.18.33](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/)。实验内核使用 QEMU 自带的 FDT，不能用于刷机。工作流不产生手机 boot.img，也不需要手机镜像、实机设备树、个人 ADB 密钥或设备原始日志。测试密钥、虚拟磁盘和带测试宿主的 initramfs 只在云端临时目录中生成。

为了保留 [12 月 10 日 USB 诊断版](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48563494744)的可复现性，观测代码通过[单独补丁](../mt6885/ufs-observe.patch)接入。[第一次对照](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52107734576)中，未启用的条件编译段也使初始化符号名里的行号变化，整个 Image 的差别仅在 20 字节的 GNU Build ID。隔离补丁后，[USB 诊断版重编](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52108454874)的 Image、Image.gz、System.map、最终配置与三个引导封装均与原构建逐字节相同。运行机安装的全部软件包清单有差异，工具链和必要的构建依赖版本一致。

## MT6885 固件交接

[初次观测版](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52104133450)和[补丁隔离后的重编](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52108464317)也得到相同的 Image、Image.gz、System.map、配置与三份引导封装。两轮合成设备树均拒绝 77 个变异输入和 15 个冲突属性。所有时钟、供电测试使用模拟输入，未取得新的手机读数。

[原厂 MT6885 设备树](https://github.com/realme-kernel-opensource/realme_X7_X7Pro_X7ProExtreme_X7-5G_Q2Pro_V15_V5_Q2_Narzo30pro-5G_7-5G-AndroidS-kernel-source/blob/f0c2afc4d8aa699bacae223bf7506d6912e08da6/arch/arm64/boot/dts/mediatek/mt6885.dts)给出的 UFSHCI 区域为 `0x11270000 + 0x2300`，使用 SPI 105，收发各两条通道。M-PHY 区域为 `0x11fa0000 + 0xc000`。VCC 指向 VEMC，原厂描述 VCCQ2 由外部 LDO 提供。VUFS 监测位不能单独证明 VCCQ2 供电。

[ACK 主控制器](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/ufs/host/ufs-mediatek.c)匹配 MT8183、MT8195。[ACK M-PHY](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/phy/mediatek/phy-mtk-ufs.c)需要 `unipro` 和 `mp` 两个时钟。原厂使用另外一套兼容串和时钟列表。[原厂平台驱动](https://github.com/realme-kernel-opensource/realme_X7_X7Pro_X7ProExtreme_X7-5G_Q2Pro_V15_V5_Q2_Narzo30pro-5G_7-5G-AndroidS-kernel-source/blob/f0c2afc4d8aa699bacae223bf7506d6912e08da6/drivers/scsi/ufs/mediatek/mt6885/ufs-mtk-platform.c)还涉及参考时钟、复位、外部供电与安全固件协调。当前保留原厂节点，不替换兼容串，不绑定相近芯片的驱动。

[匹配器](handoff-fdt.h)核对主机、PHY、供电引用、时钟来源、ID 与名称、地址和中断。在原有 USB 电源自检、MT6359P 识别和接线条件通过后，[独立采样逻辑](handoff-readout.h)从下列位置读取两组状态。新增代码不映射 UFSHCI 或 M-PHY，不写时钟、供电、复位和存储介质。PMIF 仍需向上层接口提交读请求并确认完成，沿用已有的超时限制和读操作。

| 资源 | 观测值 |
| --- | --- |
| INFRACFG_AO + `0xac` | 位 11、12、13、28、29、30 依次为 UniPro 系统、UniPro tick、MP SAP、UFS、AES 和 UFS tick 的门控状态 |
| INFRACFG_AO + `0xc8` | 位 5 为 UFS AXI 门控状态。上述状态为 1 表示门控 |
| TOPCKGEN + `0xd0` | 位 18 至 16 是 UFS 父时钟选择，位 23 作为原始位保留。未测频率或 PLL 锁定 |
| MT6359P | 仅读取 VEMC、VUFS、VA12、VA09 的使能监视位。采样一致只说明读数稳定 |

时钟解码参考[原厂时钟驱动](https://github.com/realme-kernel-opensource/realme_X7_X7Pro_X7ProExtreme_X7-5G_Q2Pro_V15_V5_Q2_Narzo30pro-5G_7-5G-AndroidS-kernel-source/blob/f0c2afc4d8aa699bacae223bf7506d6912e08da6/drivers/clk/mediatek/clk-mt6885.c)，监测位参考 [ACK MT6359 稳压器](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/regulator/mt6359-regulator.c)。两组读数不一致、保留编码或读取失败时，输出状态码并清空各数值。UFS 节点不匹配只跳过附加采样，原有 USB 和看门狗检查仍然有效。

`/sys/kernel/rmx_ufs_handoff` 只提供启动时缓存的单条记录，读取不会再次访问硬件。格式为 `RMXUFS1:<32位十六进制载荷>:<8位CRC32>`。载荷按顺序记录状态、门控、父时钟选择与监测位，每项 8 个字符。状态 0 至 6 依次表示未执行、节点不符、前提缺失、时钟读取异常、供电读取异常、两组不一致、已采样。控制台另写 31 份带序号记录。解码器对控制台要求至少两个不同序号通过校验，发现互相矛盾的有效载荷会中止。

## 只读验证

[提交策略](media-policy.h)由[固定版本的集成脚本](install-media-policy.py)注入实验内核。脚本核对 UFS 核心文件的原始哈希、两个命令提交点和编译后的内容。SCSI 仅允许读取和发现所需命令，拒绝向设备发送数据的请求。管理通道允许 NOP、读取描述符、读取属性、读取标志和初始化所需的 `SET_FLAG(fDeviceInit)`。初始化会改变控制器与链路状态，因此“介质写入为零”不表示整个协议无状态变化。

- 初始实验发现 `WRITE_ATTR` 请求。[受限版本](trace_check.py)在内核侧拒绝它，单独比对控制器追踪、初始化标志次数以及被拒绝的属性。实验中可能看到异常事件控制、电流等级与 RTC 更新返回 `-EROFS`。此配置仅用于隔离验证。
- 每次新建 4 KiB 逻辑块的虚拟 UFS，后端以只读方式打开。比较运行前后磁盘 SHA-256、整盘和分区的来宾摘要、LUN、分区名、起点、长度、只读标志及写操作拒绝。虚拟控制器的 SCSI 操作码和读次数由独立追踪核验。
- [ACK 的 GPT 解析器](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/block/partitions/efi.c)默认从有效主表定位备用表。缺少有效主表时，只有专门的虚拟恢复用例增加 `gpt` 启动参数。主表损坏的默认和恢复用例使用逐字节相同的介质。另一组以两个无分区表的小 LUN 开头，只让 LUN 2 携带 GPT。
- [LP 用例](lp_fixture.py)在第三个 LUN 的 GPT 分区中生成两个元数据槽及各自备份。解析依据 [AOSP 格式](https://android.googlesource.com/platform/system/core/+/a3b721a32242006b59cb12bd62c9133632af3a2d/fs_mgr/liblp/include/liblp/metadata_format.h)和[读取逻辑](https://android.googlesource.com/platform/system/core/+/a3b721a32242006b59cb12bd62c9133632af3a2d/fs_mgr/liblp/reader.cpp)。来宾在核对受信的合成元数据摘要后，从盘上解析线性映射，按逻辑顺序连接五段 EROFS 与四段 ext4。挂载使用只读、禁止设备、禁止执行和忽略 SUID 的选项。ext4 不回放日志。
- 普通 SCSI 磁盘拒绝打开写句柄。只读 dm 设备在此内核中允许 root 打开写句柄，[块层](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/block/fops.c)在实际写入处拒绝操作。仅在 QEMU 的两个一次性 dm 卷上检查 `pwrite` 返回 `EPERM`，再核对内容和控制器追踪。测试宿主不会打入手机诊断 ramdisk。
- USB 使用 `dummy_hcd`、FunctionFS、临时认证密钥及现有诊断 PID 1。UID 2000 从 sysfs 读取状态，无法读取原始块设备。挂载用例还通过 ADB 核对两个文件摘要，另一个用例在相同连接上空闲 60 秒后复查。

[QEMU PCI UFS](https://www.qemu.org/docs/master/system/devices/ufs.html) 不覆盖 MT6885 的时钟、PHY、DMA、真实设备功耗和复位。当前模拟器可报告 DME 通道查询失败，不能从虚拟盘读通推断真实链路档位。虚拟 USB 也没有驱动手机的 MTU3。

## 高编号分区和 Android 文件系统

三个稀疏分区表分别把 `super` 放在第 1、64、128 项。另外的密集表用例有 64 个有效分区，使用全零磁盘 GUID、独立的非零分区 GUID、预留间隔和一个早于表头声明下界的分区起点。起点仍在 GPT 数组之后，分区之间没有重叠。用例只记录 ACK 的识别行为，不修复分区表。依据 sysfs 的 SCSI 地址区分 LUN，逐项复核分区编号、起点、名称与内容，避免假定 `sdc` 总是第三个 LUN。

[原厂 Android S GPT 解析器](https://github.com/realme-kernel-opensource/realme_X7_X7Pro_X7ProExtreme_X7-5G_Q2Pro_V15_V5_Q2_Narzo30pro-5G_7-5G-AndroidS-kernel-source/blob/f0c2afc4d8aa699bacae223bf7506d6912e08da6/block/partitions/efi.c)在内存中替换部分分区名。[ACK 分区事件](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/block/partitions/core.c)使用解析出的标签。为验证两者衔接，[虚拟机测试宿主](guest-alias.h)保留原名称，仅对原厂表中 7 个完整标签添加别名，拒绝重复名称、别名冲突与非法路径。每个链接均核对设备号，认证 Shell 再检查 71 条路径均不能直接读取。此逻辑只存在于临时 devtmpfs 中，未接入 Android ueventd 或手机内核。

[EROFS 测试卷](lp_fixture.py)覆盖普通 LZ4 和 16 KiB 压缩簇上限。[合成 ext4 生成器](shared-ext4.c)使用 [libext2fs](https://github.com/tytso/e2fsprogs/blob/v1.47.0/lib/ext2fs/fileio.c) 在匿名内存文件里生成共享数据块，重新只读打开后检查测试文件第 0 和第 7 逻辑块对应同一物理块。其后才生成只读虚拟 UFS 后端。第四版结果在密集表用例中还通过同一认证连接依次传输两个二进制文件，复核字节数、顺序、流标识及接收端 SHA-256。

## 已知限制与复现方法

[早期一次失败](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/52105621467)发生在主 GPT 损坏用例完成磁盘检查之后、取得 ADB 成功标记之前。虚拟控制器的调用栈涉及 `dummy_timer`、FunctionFS 完成回调和 `queued_spin_lock_slowpath`。尚不能确定根因。为保留相同条件，每个新套件使用 2 个虚拟 CPU，先执行多线程 TCG 主用例，再重复四组三个用例并增加单线程 TCG 对照。任何一次异常都会使整个任务失败。多轮通过不能排除偶发故障，也没有证据把这次异常归因于手机的 MTU3 或 TOPRGU。

GitHub Actions 的构建与测试产物保留 14 天。先运行 `ufs-lab-kernel.yml`，再把成功的运行编号填入 `ufs-lab.yml` 的 `kernel_run`。第三版起，测试产物会保存合成控制器事件和提交策略记录。复核程序根据记录重算操作码、读写次数、初始化与属性拦截次数，再对照报告中的合计值。第四版还会重建两个文件的期望摘要。校验和用于发现传输或保存错误，核对产物来源时还需检查仓库、工作流和提交。

## 离线复核

以下命令都从仓库根目录执行。单元测试无需设备。后面的检查只接受已保存的输入。

```sh
python -B -m unittest discover -s bringup/ufs -v
python -B -m unittest discover -s bringup/usb-gadget
python -B bringup/ufs/replay_report.py UFS_RESULTS_DIRECTORY --schema 4 --image LAB_KERNEL_DIRECTORY/Image --test-revision TEST_COMMIT
python -B bringup/ufs/check_handoff.py --checker CHECKER --dtb CAPTURED_DTB --baseline-checker PRIOR_CHECKER
python -B bringup/ufs/decode_handoff.py SAVED_SYSFS_RECORD
python -B bringup/ufs/decode_handoff.py --pstore SAVED_CONSOLE
python -B bringup/ufs/lp_layout.py RAW_SUPER_IMAGE --fstab SAVED_FSTAB
```

`lp_layout.py` 只接受单设备、4 KiB、普通原始文件、只读线性映射。它核对所有槽的双份元数据、表边界、区间重叠和分组容量。在每个分区的首个 4 KiB 块中读取偏移 1024 至 4095 的内容，核对识别出的 [EROFS](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/fs/erofs/super.c) 和 [ext4](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/fs/ext4/super.c) 声明的大小与可用超级块校验。无法识别的签名单独计数。可选的 fstab 检查按源名称和文件系统类型匹配第一阶段逻辑挂载，跳过之后的 bind 挂载。输出不含文件内容。不会选择当前槽位、挂载原始镜像、检查 AVB 信任链或判断 Android 已能启动。

## 真机和 Android 验证范围

真机流程先取得交接快照，复核电源、时钟、复位和 DMA 地址范围，再逐阶段验证控制器、链路、只读分区、文件系统和停队结果。完整 Android 启动还需要第一阶段 init、可信启动、相关存储驱动及用户空间兼容性验证。
