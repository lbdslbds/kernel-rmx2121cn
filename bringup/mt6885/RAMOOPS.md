# 4.14 与 6.18 持久日志布局

## 2026-12-10 的跨内核取回结果

原 recovery 已多次取回 6.18 写在 `0x4d05f000` 的控制台，包括[首次诊断启动](../../reports/device-ack618-20261210.json)和 [PMIF 实测](../../reports/device-pmif-20261210.json)。后续[两次 USB 端口测试](../../reports/device-usb-port-20261210.json)均未取回控制台。recovery 两次都报告持久 RAM 的写入位置大于有效长度。日志没有标明具体分区，无法据此确定丢失原因或最后执行位置。

在 DTBO 工作流同时选择 `phone_usb_probe_only` 和 `mirror_console`，可构建双控制台诊断版本和配套的 QEMU 测试。默认版本仍只使用一个控制台。双份版本沿用原厂预留区，保留 44 个区间，调整其中两个相邻区间的边界。

| 原厂用途 | 半开物理区间 | 双控制台版本 |
| --- | --- | --- |
| 崩溃记录 | `[0x4d010000, 0x4d05f000)` | 保留 |
| console | `[0x4d05f000, 0x4d09f000)` | 主日志，预期导出为 `console-ramoops` |
| bconsole | `[0x4d09f000, 0x4d0df000)` | 副本，原厂源码对应 `console-ramoops-2` |
| ftrace 和 pmsg | `[0x4d0df000, 0x4d0f0000)` | 保留 |

[诊断补丁](ramoops-mirror.patch)仅在专用设备树属性存在且范围、尺寸、映射和 ECC 设置匹配时启用。每份日志有独立的 DBGC 环形缓冲头。启用此模式会复用旧 bconsole 内容。两个缓冲区共用同一片 DRAM，断电或跨重启内存损坏可能同时影响两份日志。

QEMU 测试在诊断 PID 1 进入等待后暂停虚拟机，读取两块连续的 256 KiB 物理内存，按原厂头格式检查签名、位置和长度，重排环形数据并逐字节比较。真机另需经过按键和 recovery 验证。取回时应核对本轮内核标记、主副文件哈希和启动前基线。若只有部分记录，按最后一条有效消息描述进度，保留未确认项。

[双控制台真机测试](../../reports/device-usb-mirror-20261210.json)只取回主文件。两次读取的 18,003 字节完全相同，含 94 个零字节。recovery 还报告了一处无效缓冲头，无法确定对应哪个区。残留的 USB 采样和诊断程序标记可用于判断执行阶段。端口值、等待标记和副本能否跨复位保留均未确认。

后续探针在每份控制台中重复记录同一次采样，使用 CRC32 检查结果。请对每个原始文件单独运行[恢复工具](../usb-gadget/README.md)，并与启动前基线比较。若两份有效结果不同，保留两份并将本轮标为未确定。旧日志没有这些记录，无法补做校验。

## 让原 recovery 能导出短日志

普通环形缓冲区尚未写满时，写入位置和有效长度相等。只要位置损坏后超过长度，原厂读取器就会丢弃整份记录。此时文件还未导出，主机上的 CRC 工具无法介入。

新版双控制台在注册前用空白行填满两个物理区的数据部分，再将各自的逻辑环设为 240 KiB 并填满。原厂的 12 字节头、签名、物理边界和其他保留区保持不变。正常写入从位置零开始，长度保持为 `0x3c000`。即使长度略微变大，物理区尾部也已初始化。导出的文件可能以大量空白行开头，请保留原始字节。

在短日志场景下，[头部测试](../usb-gadget/check_console_headers.py)分别翻转位置和长度各自低 18 位中的一位，按原厂顺序重排数据，再检查全部 63 份记录。每区共测 36 种单比特错误。签名损坏、位置或长度越界、严重数据损坏以及断电仍可能使恢复失败。较长日志也可能失去上述余量。普通单控制台版本保持原有行为。

[首版纠错真机测试](../../reports/device-usb-crc-20261210.json)中，原 recovery 报告两处无效缓冲头。其中一处位置为 31,468，长度为 31,462。两次采集均没有文件。[初始化两个环后的测试](../../reports/device-usb-pad-20261210.json)取回一份 245,760 字节的主日志。两次读取一致，重复记录可恢复。副本未导出，日志中的另一处无效头警告没有指明所属区域。跨重启留存仍需逐次核验。

以下为早期调查，表中 ACK 列描述直接沿用原厂参数的假设布局。

## 2026-10-30 的离线调查

不能直接把原厂 ramoops 参数视作 6.18 与 recovery 的兼容日志通道。这里是下一阶段的设计依据，尚未添加 ramoops 设备树节点或生成测试镜像。

2026-10-31 已补充 [受控真机证据](../../DEVICE_TEST_20261031.md)：run5 的 4.14 诊断环境写入唯一 kmsg 标记，经 bootloader 回到原 recovery 后成功取回。recovery 的 record/ftrace/console/pmsg/base/total/mem_type/ECC 实际参数与下述推导值一致。这个结果仍不证明 6.18 布局兼容、强制复位或更早阶段的日志可用。

固定 [OEM 4.14 ram.c](https://github.com/realme-kernel-opensource/realme_X7_X7Pro_X7ProExtreme_X7-5G_Q2Pro_V15_V5_Q2_Narzo30pro-5G_7-5G-AndroidS-kernel-source/blob/f0c2afc4d8aa699bacae223bf7506d6912e08da6/fs/pstore/ram.c) 与 [ACK 6.18 ram.c](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/fs/pstore/ram.c) 的分区顺序不同。OEM 多一个 `bconsole`，并把 ftrace 放在 pmsg 前面。

实机 probe 日志确认总区间为 `0x4d010000 / 0xe0000`，console 为 `0x40000`，pmsg 为 `0x10000`。根据固定 OEM 源码默认值和捕获的参数路径，复现内核的 record/ftrace 大小推导为各 `0x1000`、mem_type 为 0、ECC 为 0；这不等于直接读回原 Android/recovery 二进制中的全部驱动变量。

在上述条件下，由源码算得：

| 区域 | OEM 4.14 起址 / 大小 | ACK 6.18 沿用参数时起址 / 大小 |
| --- | --- | --- |
| dmesg records | `0x4d010000 / 0x4f000` | `0x4d010000 / 0x8f000` |
| console | `0x4d05f000 / 0x40000` | `0x4d09f000 / 0x40000` |
| bconsole | `0x4d09f000 / 0x40000` | 无 |
| ftrace | `0x4d0df000 / 0x1000` | `0x4d0ef000 / 0x1000` |
| pmsg | `0x4d0e0000 / 0x10000` | `0x4d0df000 / 0x10000` |

ACK console 恰落在旧 bconsole 区。固定 OEM reader 可能把它导出成 `console-ramoops-2`，但尚未验证当前 recovery 的实际兼容性。两版 console 环形缓冲区均使用 DBGC 签名和 12 字节头；格式相近不能代替跨内核取回测试。

已有证据支持一次原 Android→recovery 温重启后的日志取回：保存的 console 包含前次约 616 秒启动的 reboot-to-recovery 标识，而 recovery 自身日志从零开始。两次最小诊断环境未挂载 pstore，因此其空目录不能证明日志丢失。6.18→recovery、强制复位、看门狗复位和断电后的留存均未验证。

候选方案是只将 ACK console 对齐旧 console 子区，显式关闭 record/ftrace/pmsg，并保护外围全部保留内存。实施前仍须确认 recovery 实际区间、bootloader 对新 DT 的修改及参数/DT 是否会重复注册 ramoops。ACK DT 路径的 record/ftrace 默认值为零，与模块参数路径不同，必须显式定义布局。

已构建的 ACK 配置包含 `CONFIG_PSTORE=y`、`CONFIG_PSTORE_RAM=y`、`CONFIG_PSTORE_CONSOLE=y`。ramoops 仍需要初始化成功才能记录日志，不能代替在更早阶段失效时的物理串口。
