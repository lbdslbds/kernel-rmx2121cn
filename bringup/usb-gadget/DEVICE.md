# RMX2121CN 的 USB2 诊断内核

该构建用于短时间接线测试。原系统的 boot、恢复环境和返回 Fastboot 的按键路径必须与本机备份匹配。GitHub Actions 只生成通用构建产物。包含原厂设备树和主机公钥的 boot 在本机单独封装。不要把这版作为日用内核。

## 2026-12-10 真机结果

[两轮实测摘要](../../reports/device-usb-adb-20261210.json)记录了同一台手机上的测试。第二版在 Windows 上完成枚举，WinUSB 工作正常。手机报告 `mtk-tphy` 和 `mtu3` 已绑定，UDC 为 `high-speed` 和 `configured`。两份控制台均恢复了 512 字节的 bulk OUT 最大包长和认证成功标记。每条记录均有 31 个通过 CRC 的副本。

本机最初运行的 ADB 服务使用另一处密钥目录，客户端显示未授权。切换到持有匹配密钥的当前用户服务后，标准客户端成功执行 `adb shell`。排查时可在本机用 `adb server-status` 核对服务版本和密钥目录。请勿公开其输出或复制私钥到设备。

Shell 返回 `6.18.33-rmx2121-usb-device`，UID 和 GID 均为 2000，有效能力集为空。一次验证中，控制器中断计数从 457 增至 691。两组各五次回显和请求摘要比对均通过。并行检查期间有一次全零数据校验未通过，原因未确定。随后逐条执行，10 份全零数据和 10 份递增图样均逐字节匹配，每份 8192 字节。

**连接仍会周期性中断。** 相邻两次枚举约隔 48 秒。断开前最后一次成功读取的内核运行时间为 28.14 秒，重连后为 6.36 秒，说明内核重新启动。不同连接和最终持久日志可能来自不同次启动。最后两份控制台没有完整的 panic 标记，仍不能排除更早的异常。两轮都只临时改写 boot，回读确认四个分区与备份一致，原 Android 17 已启动。

下一步应在替换内核命令行前，仅提取原设备树 `/chosen/bootargs` 中的 `androidboot.bootreason` 类别，并与自动重启前后的运行时间对应。按键返回及进入 recovery 会改变本次启动原因。实测设备树含 `/toprgu@10007000`，本内核未启用 `CONFIG_WATCHDOG`。先核对 SoC 和 PMIC 的复位状态及读取副作用，再判断是否有固件遗留的看门狗在运行。现有证据无法确定复位来源。

## 驱动接管

[手机内核工作流](../../.github/workflows/usb-device-kernel.yml)选择 `RMX_USB_DEVICE=1`。原来的只读探针和普通单控制台构建仍可单独使用。新版本会在检查通过后复位 USB 控制器，初始化 PHY，并使用中断和 DMA。块存储、网络、模块、主机模式、双角色切换和虚拟控制器保持关闭。

1. [设备树适配](../mt6885/usb-device-fdt.h)在内存副本中检查原节点、GIC 和 SPI 96，停用重叠的厂商 USB 节点。设备端 MAC 占用 `[0x11201000, 0x11203e00)`，IPPC 单独占用接下来的 256 字节。T-PHY v2 只映射端口零的 USB2 寄存器。禁用 USB3 端口，最高速率设为 high-speed。
2. [供电探针](../mt6885/usb-power-readout.h)在 MTU3 驱动注册前复核 PMIF、芯片号、VUSB 与 VA09 使能、时钟门、复位、PLL、端口方向、VBUS、模拟电源位和端点能力。保留本轮接管前快照。检查未通过时，[MTU3 补丁](../mt6885/mtu3-device.patch)在复位和资源申请前退出。
3. 本次启动沿用固件已开启的时钟和电源。固定供电节点使用原厂标称值，不控制 GPIO 或编程 PMIC。尚未接入完整时钟、电源管理和 Type-C 角色切换。驱动使用 32 位 DMA 掩码，内核启用低地址分配区和 SWIOTLB。
4. [诊断 PID 1](phone-init.c)等待唯一的 UDC，配置 FunctionFS 的 ADB 接口。它没有挂载手机数据分区。启动阶段写入带 CRC32 的重复记录，可用 `python3 bringup/usb-gadget/recover_stages.py console-ramoops` 检查。每份文件需单独与启动前基线比较。环形日志中恢复的标记不保证顺序。

## 从上拉请求到主机配置

[第一版真机内核](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48551663585)在两份控制台中都留下了 `init`、`udc-found` 和 `udc-bound`。MTU3 报告请求 D+ 上拉。Windows 采样没有看到目标设备，日志中也没有通过校验的 `configured`。仅凭上拉请求无法确认引脚电平或协商速率。

[有线会话版](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48555776526)参照原厂 MT6885 的 PHY 和手机端 MAC 设置。在交接校验通过且新 PHY 节点显式选择该模式时，驱动为端口零选用软件提供的 VBUSVALID、AVALID 和 SESSEND。MTU3 请求 USB2 上拉时设置内部 VBUS 会话输入，撤销上拉时清除。PHY 断电路径也会释放会话覆盖。这些位不向线缆供电。两处同时改变，单次结果无法区分各自的作用。

**测试全程保持接线。** 当前只在交接时检查 VBUS，没有实现拔线检测、重新协商或供电管理。不要据此启用 OTG、充电控制或长期运行。后续需要接入 MT6360 的实际连接状态，并在断开时撤销会话。

控制器注册约 5 秒后，内核在锁内采样一次，释放锁后写入与 PID 1 相同格式的 CRC 记录。读数的含义如下。

| 记录 | 含义 |
| --- | --- |
| `connect-power` | 请求上拉时回读的 POWER_MANAGEMENT，未执行请求时保持初始值 0 |
| `mac-active` | 采样时驱动是否处于活动状态，值为 0 时跳过当时的寄存器读取 |
| `irq-count`、`irq-levels`、`usb2-events` | 到采样时为止的中断处理次数、已启用一级中断位的并集和 USB2 事件位的并集 |
| `irq-pending`、`irq-enable` | 采样时一级中断状态与使能值 |
| `mac-misc`、`mac-power`、`mac-devctl`、`mac-conf` | 采样时 MAC 会话输入、上拉、设备控制和链路配置 |
| `ippc-otg`、`ippc-u2` | 采样时的 OTG 状态与 USB2 端口控制 |
| `configured`、`authorized` | FunctionFS 启用时的 bulk OUT 最大包长，以及挑战签名通过的标记 |

缺失的记录表示未知。交接快照早于驱动复位，不能用来判断上拉后的状态。主机端需要另行核对设备、驱动绑定、Shell 输出和传输内容。

## 认证与可用命令

[用户空间工作流](../../.github/workflows/usb-diagnostic-init.yml)在 ARM64 上静态链接诊断程序，并提供发行版的静态 BusyBox。测试用的临时私钥只进入一次性虚拟机测试归档。实际手机归档只放本机已授权的 RSA-2048 公钥，路径是 `/host.pem`。请勿提交含本机公钥的镜像或任何私钥。

[诊断 ADB 服务](diag-adb.c)向客户端发送随机挑战，校验固定公钥的签名，拒绝动态添加密钥。命令进程清空附加组，以 UID/GID 2000 运行并设置 `no_new_privs`。当前支持一个传统 Shell 流，提供 BusyBox 命令。未实现 shell v2、交互式终端分配、同步文件、端口转发、软件包安装、root 或 ADB 重启服务。设备使用固定的诊断序列名，一次只连接一台测试机。

```sh
adb -s RMX2121DIAG get-state
adb -s RMX2121DIAG shell uname -r
adb -s RMX2121DIAG shell id -u
adb -s RMX2121DIAG shell cat /sys/class/udc/*/current_speed
```

## 验证范围

标准 adb 客户端测试使用临时密钥和仅在测试中编译的本地套接字入口。QEMU 测试运行实际的 ARM64 诊断程序，用虚拟 USB 主机完成枚举、签名握手、UID 和内核版本检查。实验内核需要 `CONFIG_FUTEX=y`。可以指定本仓库成功的 `usb-gadget-lab.yml` 运行编号复用产物，留空则重新编译。两种测试均无法覆盖手机的 PHY、电源和真实中断路径。

本机封装时还需核对两次 Actions 的提交和哈希，使用同轮构建的设备树检查程序回放本机 FDT，核对保留区、内核装载范围和原 boot 头。真机验收需分别记录主机枚举、UDC 状态、签名认证后的命令输出及原分区恢复校验。
