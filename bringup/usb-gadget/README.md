# ACK 6.18 USB 诊断

真机 USB2 驱动、启动检查、会话设置和认证 Shell 见[真机接入说明](DEVICE.md)。下文保留早期虚拟控制器实验和硬件取样依据。

在 GitHub Actions 运行 **ACK 6.18 FunctionFS USB loopback - QEMU only**。它在固定 ACK 上启用虚拟 USB 主机与设备控制器，创建一个 FunctionFS 功能，用同一个 QEMU 客体里的 USB 主机驱动执行枚举、接口声明、bulk OUT 和 bulk IN。收到的回环数据必须逐字节符合预期。测试使用合成的 USB 功能，模拟端点不访问手机。

2026-12-10 的云端运行通过 480 Mbit/s 枚举与 FunctionFS 双向传输。首次测试的端点反查失败，后续采用 `FUNCTIONFS_ENDPOINT_DESC` 获取配置后的端点地址。成功运行的控制台 SHA-256 为 `c7bdd23a4e135e1facf9b221ef1f2762549e472767b3ec350ad8880470131075`。[QEMU 通过记录](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48530987403)

最新[驱动编译和回环报告](../../reports/usb-drivers-qemu-20261210.json)核对了 `mtu3_probe`、`mtk_tphy_probe` 两个入口。MTU3 只编入设备端模式。QEMU 仍使用 `dummy_udc.0`，完成 480 Mbit/s 枚举和双向传输。真机探针与该回环内核分别编译。

## RMX2121CN 板级依据

实机 4.14 的 `musb-hdrc` 由 `mtu3_phone` 注册，设备端进入 high-speed。ACK 的 MTU3 gadget 模式可用于后续 USB 2.0 诊断。原厂 MAC 区间和 IPPC 可对应到 ACK 的同名资源，USB2 PHY 的三个寄存器区也与 T-PHY v2 对应。[真机硬件字段](mt6885-device.json)

原厂驱动使用 `vusb` 和 `va09`。真机 4.14 的 `10026000.pwrap/driver` 指向 `mt-pmic-pwrap`，配置启用了 `CONFIG_MTK_PMIC_WRAP`，关闭了 `CONFIG_MTK_PMIC_WRAP_HAL`。对应的[原厂驱动](https://github.com/realme-kernel-opensource/realme_X7_X7Pro_X7ProExtreme_X7-5G_Q2Pro_V15_V5_Q2_Narzo30pro-5G_7-5G-AndroidS-kernel-source/blob/f0c2afc4d8aa699bacae223bf7506d6912e08da6/drivers/soc/mediatek/mtk-pmic-wrap.c#L1655-L1700)使用 PMIF v3。其 SWINF2 读通道与固定 ACK 的 MT6873 表一致。完整驱动还需核对中断、时钟和初始化路径。

原厂日志确认 Type-C 芯片是 MT6360，TCPC 使用 I²C 地址 `0x4e`。固定 ACK 已含 MT6360 TCPCI，驱动从 MT6360 MFD 父设备取得 regmap，父设备绑定示例使用 `0x34`。需要将原厂独立 TCPC 节点和板级 IRQ 迁到现有 MFD 结构，并先适配 MT6885 的 I²C5 与中断来源。[固定 ACK 驱动](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/usb/typec/tcpm/tcpci_mt6360.c) · [设备树绑定](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/Documentation/devicetree/bindings/usb/mediatek%2Cmt6360-tcpc.yaml)

在 DTBO 工作流选择 `phone_usb_probe_only` 可单独编译供电探针。探针核对原 FDT 和 PMIC AP 时钟，检查 PMIF 初始化标志与 SWINF2 就绪位。每次读取都等待通道空闲，把字节地址写入 `0xc80`，等状态机进入 6，从 `0xc94` 取值，通过 `0xca4` 确认，再等待空闲。超时或就绪位消失会中止读取。探针不复位总线，不写 PMIC 寄存器。通过 `0x5aa5` 自检和芯片识别后，分别记录电源监视位、软件请求和 VA09 档位。监视位只能说明使能状态，实际电压需另行测量。

2026-12-10 的真机探针确认 `sys_ck`、`rel_clk` 和 PMIC AP 时钟均已开启。首次探针误用了旧 HAL 寄存器，提前返回，无法判断 PMIF 初始化状态。原 recovery 取回修正后的 PID 1 等待标记，44 个保留区与首次 6.18 真机结果一致。测试后原 boot 已完整读回，Android 17 正常开机。[真机探针报告](../../reports/device-usb-power-20261210.json) · [探针编译](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48530479099) · [DTBO 与内存回归](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48530001355)

更正寄存器后，真机返回 PMIF 初始化值 `1`、SWINF2 状态 `0x8441`、自检值 `0x5aa5` 和 MT6359P 芯片号 `0x5930`。VUSB 两个软件使能位、VA09 软件使能位和两路监视位均为 1。VA09 选择值 2 对应 ACK 表中的标称 0.8 V。8 个 CPU 上线，44 个保留区逐项匹配，PID 1 进入等待。测试结束后原系统已恢复。[实测报告](../../reports/device-pmif-20261210.json) · [云端编译](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48537175385)

## 端口探针和日志恢复

端口探针核对控制器和 PHY 的设备树资源、端口引用、时钟和电源监视位。读取 IPPC 后，只有硬件 ID 与原系统记录一致才读取 PHY。设备端 MAC 另需满足时钟、复位、供电和端口方向条件。该探针不更改 USB 控制寄存器。

前两次端口测试未取回可判读的日志。[测试记录](../../reports/device-usb-port-20261210.json) · [双控制台布局](../mt6885/RAMOOPS.md)

用 `python3 bringup/usb-gadget/decode_port.py <console文件>` 解析单次快照。解析器会拒绝重复或缺失的字段，并检查是否按端口方向、复位和时钟状态跳过了 MAC。寄存器快照不证明主机已枚举。

[双控制台测试](../../reports/device-usb-mirror-20261210.json)取回一份受损日志。可辨认的片段包括 PHY 和设备端 MAC 采样标记、读取后的输出，以及诊断程序取得的 6.18.33 版本。无法据此确定寄存器值、端点数量或最后的等待状态。原 Android 17 已恢复。

后续版本只采样一次，将同一组数据错开位置写入 63 次，每条带 CRC32。在仓库根目录对每份原始控制台文件单独运行下列命令。

```sh
python3 bringup/usb-gadget/recover_snapshot.py console-ramoops
```

先核对本轮镜像、启动标记和采集前基线。工具会跨环形边界查找记录，检查完整副本，并在可识别副本达到三份时尝试按位多数表决。只有唯一通过 CRC 和字段检查的结果才可接受。若两份控制台的有效寄存器值不同，仍需重新核实。没有导出文件、记录全部丢失或旧版没有写入校验记录时，工具无法恢复数值。

[GitHub Actions 纠错测试](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48543978601)使用与手机版本相同的编码代码，在 QEMU 写入已知样本。测试在每份记录的前缀和数据中翻转多个位，再从一条记录中间切开并旋转日志。两块缓冲区各有 63 份受损记录，均独立恢复了 19 个预期数值。可对下载的内存文件运行 `python3 bringup/usb-gadget/recover_snapshot.py --verify-qemu qemu-oem-consoles.bin` 复核。[模拟结果](../../reports/usb-snapshot-qemu-20261210.json)仅覆盖这组损坏条件。

## 真机恢复结果

[第一次带 CRC 的测试](../../reports/device-usb-crc-20261210.json)没有导出日志。[调整日志头后的测试](../../reports/device-usb-pad-20261210.json)取回一份主日志。启动前基线没有快照。启动后两次读取一致，识别出同一次采样的 63 份副本，各自都未通过校验。按位表决后，最接近的一位仍有 54 票对 9 票。独立计算的 CRC32 同为 `6e6be3f9`。诊断程序挂载 proc 成功的标记完整，最后的等待标记已损坏。

| 采样项 | 结果 | 接入意义 |
| --- | --- | --- |
| IPPC | ID `0x20180724`，PLL 稳定，USB2 MAC 复位已解除，端口未选择主机模式 | 能读取设备端寄存器 |
| USB2 PHY | `FORCE_SUSPENDM=1`，`SUSPENDM=0`，BC1.1 开关关闭 | 交接时仍强制挂起，需核对初始化和唤醒顺序 |
| 设备端 MAC | `EPINFO=0x808`，发送与接收各 8 个端点，高速使能，软连接关闭 | 枚举和实际速率仍需从主机侧验证 |

固定 ACK 的 [T-PHY 驱动](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/phy/mediatek/phy-mtk-tphy.c)在 USB2 初始化时解除强制挂起，在上电时设置会话相关信号。下一步需对照原厂 MT6885 的电源、时钟和校准流程，再验证设备端中断、DMA 与枚举。本次探针没有启用 USB 协议栈。单次交接读数不能直接用作长期供电或 PHY 调参值。

## 接入 ACK 设备端驱动前的地址检查

原厂设备树把 256 字节的 IPPC 全部包含在 MAC 的 12 KiB 区间内，PHY 节点还重复列出 IPPC。原厂平台代码用 `devm_ioremap` 映射 IPPC。固定 ACK 的 [平台驱动](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/usb/mtu3/mtu3_plat.c)和[设备端驱动](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/usb/mtu3/mtu3_core.c)分别用 `devm_platform_ioremap_resource_byname` 申请 IPPC 和 MAC。直接复制原厂范围会产生资源冲突风险。

在仓库根目录运行 `python3 bringup/usb-gadget/check_mtu3_resources.py running-device-tree.dtb` 可离线核对。真机适配将 MAC 限于 `[0x11201000, 0x11203e00)`，由控制器单独管理 `[0x11203e00, 0x11203f00)` 的 IPPC。末尾 256 字节暂不分配。该范围覆盖当前三处 MAC 探针读数。诊断配置只启用一个 USB2 PHY 子节点，沿用固件开启的时钟和供电。原树缺少 ACK 请求的 `vusb33-supply` 描述。中断为高电平 SPI 96，原名 `ssusb_mac`，ACK 优先按 `device` 查找，也能回退到索引零。检查工具不修改设备树。

诊断镜像使用 FunctionFS 和固定主机公钥。设备节点和授权配置放在临时 initramfs，未挂载 userdata。Android 启动与 UFS 仍待移植。
