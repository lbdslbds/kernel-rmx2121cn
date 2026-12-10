# ACK 6.18 USB 诊断

在 GitHub Actions 运行 **ACK 6.18 FunctionFS USB loopback - QEMU only**。它在固定 ACK 上启用虚拟 USB 主机与设备控制器，创建一个 FunctionFS 功能，用同一个 QEMU 客体里的 USB 主机驱动执行枚举、接口声明、bulk OUT 和 bulk IN。收到的回环数据必须逐字节符合预期。测试使用合成的 USB 功能，模拟端点不访问手机。

2026-12-10 的云端运行通过 480 Mbit/s 枚举与 FunctionFS 双向传输。首次测试的端点反查失败，后续采用 `FUNCTIONFS_ENDPOINT_DESC` 获取配置后的端点地址。成功运行的控制台 SHA-256 为 `c7bdd23a4e135e1facf9b221ef1f2762549e472767b3ec350ad8880470131075`。[QEMU 通过记录](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48530987403)

## RMX2121CN 板级依据

实机 4.14 的 `musb-hdrc` 由 `mtu3_phone` 注册，设备端进入 high-speed。ACK 的 MTU3 gadget 模式可用于后续 USB 2.0 诊断。原厂 MAC 区间和 IPPC 可对应到 ACK 的同名资源，USB2 PHY 的三个寄存器区也与 T-PHY v2 对应。[真机硬件字段](mt6885-device.json)

原厂驱动同时启用 `vusb` 和 `va09`。固定 ACK 的 MT6359 regulator 已有这两路电源，MT6885 PMIC wrapper 仍需要适配。MT6873 的 WACS2 命令寄存器为 `0xc80`，MT6885 为 `0xc20`，初始化状态、数据和有效位清除寄存器也需要按 MT6885 核对。USB 驱动接入时应先验证确实获得这两路电源和两个时钟，随后再验证 PHY 供电、Type-C 设备角色以及 USB 枚举。

原厂日志确认 Type-C 芯片是 MT6360，TCPC 使用 I²C 地址 `0x4e`。固定 ACK 已含 MT6360 TCPCI，驱动从 MT6360 MFD 父设备取得 regmap，父设备绑定示例使用 `0x34`。需要将原厂独立 TCPC 节点和板级 IRQ 迁到现有 MFD 结构，并先适配 MT6885 的 I²C5 与中断来源。[固定 ACK 驱动](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/usb/typec/tcpm/tcpci_mt6360.c) · [设备树绑定](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/Documentation/devicetree/bindings/usb/mediatek%2Cmt6360-tcpc.yaml)

在 DTBO 工作流选择 `phone_usb_probe_only` 可单独编译 `phone-usb-probe`。这个诊断内核先匹配原 FDT 的时钟、PMIC wrapper 和 PMIC 节点，再读取时钟门控状态。只有 PMIC AP 时钟已打开、固件已初始化 WACS2 且只读测试值正确时，探针才读取 MT6359 系列的 `vusb` 和 `va09` 状态。命令通道仅发起读取并清除读取完成状态；电源和时钟设置由原固件保持。真机测试需要从原 recovery 取回 ramoops。

2026-12-10 的真机探针确认 `sys_ck`、`rel_clk` 和 PMIC AP 时钟均已开启。WACS2 未通过固件交接的初始化检查，探针没有发出 PMIC 读命令，`vusb` 和 `va09` 状态仍未知。原 recovery 取回修正后的 PID 1 等待标记，44 个保留区与首次 6.18 真机结果一致。测试后原 boot 已完整读回，Android 17 正常开机。[真机探针报告](../../reports/device-usb-power-20261210.json) · [探针编译](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48530479099) · [DTBO 与内存回归](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48530001355)

可用 USB 设备控制器建立后，使用 FunctionFS 运行有明确主机密钥授权的诊断 ADB。设备节点和授权配置放在临时 initramfs，避免挂载 userdata。首轮验收关注设备枚举和诊断连接，Android 启动与 UFS 留给后续阶段。
