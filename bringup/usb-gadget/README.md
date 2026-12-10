# ACK 6.18 USB 诊断

在 GitHub Actions 运行 **ACK 6.18 FunctionFS USB loopback - QEMU only**。它在固定 ACK 上启用虚拟 USB 主机与设备控制器，创建一个 FunctionFS 功能，用同一个 QEMU 客体里的 USB 主机驱动执行枚举、接口声明、bulk OUT 和 bulk IN。收到的回环数据必须逐字节符合预期。测试使用合成的 USB 功能，模拟端点不访问手机。

## RMX2121CN 板级依据

实机 4.14 的 `musb-hdrc` 由 `mtu3_phone` 注册，设备端进入 high-speed。ACK 的 MTU3 gadget 模式可用于后续 USB 2.0 诊断。原厂 MAC 区间和 IPPC 可对应到 ACK 的同名资源，USB2 PHY 的三个寄存器区也与 T-PHY v2 对应。[真机硬件字段](mt6885-device.json)

原厂驱动同时启用 `vusb` 和 `va09`。固定 ACK 的 MT6359 regulator 已有这两路电源，MT6885 PMIC wrapper 仍需要适配。MT6873 的 WACS2 命令寄存器为 `0xc80`，MT6885 为 `0xc20`，初始化状态、数据和有效位清除寄存器也需要按 MT6885 核对。USB 驱动接入时应先验证确实获得这两路电源和两个时钟，随后再验证 PHY 供电、Type-C 设备角色以及 USB 枚举。

可用 USB 设备控制器建立后，使用 FunctionFS 运行有明确主机密钥授权的诊断 ADB。设备节点和授权配置放在临时 initramfs，避免挂载 userdata。首轮验收关注设备枚举和诊断连接，Android 启动与 UFS 留给后续阶段。
