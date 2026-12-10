# RMX2121CN 诊断内核的看门狗接管

## 真机结论

2026-12-10，[接管版内核](https://github.com/lbdslbds/kernel-rmx2121cn/actions/runs/48563494744)在原来的断连时间之后仍能保持认证 ADB。与前一版相比，USB 驱动和诊断 ramdisk 保持一致。实测结果支持固件已开启看门狗、旧诊断内核未续期这一解释。

| 检查 | 实测 |
| --- | --- |
| 接管前 | MODE 为 `0x7d`，使能位为 1。LENGTH 为 `0xf000`，对应 1920 个计数，单阶段标称 30 秒 |
| 续期 | 核心每 15 秒续期。305.08 秒内计数从 1 增至 22，37 次采样的模式和时长均与初值相同 |
| 硬件计数器 | 在没有续期的相邻采样间，每秒下降量的中位数约为 32760。跨一次续期的相邻采样有 15 次观测到回升 |
| 连接 | 同一个 ADB 连接，299 次主机状态检查。运行时间从 11.56 秒增至 316.64 秒，与主机计时一致 |
| 空闲与传输 | 约 89 秒未发送 Shell 命令，随后仍能通信。13 次请求摘要及 26 份 8192 字节响应全部匹配 |

首次主机采样在枚举期间等待 ADB 服务超时。认证完成后重新开始了完整计时，没有重刷。立即读回 COUNTER 有时仍是写入前的值，因此也检查了后续采样。此次启动类别为普通重启，STATUS 为 0，无法从该字段追溯每一次旧复位。结论适用于这次接线诊断，仍需更长时间以及完整系统下的验证。

同一连接随后完成了一条 70.06 秒的 Shell 命令，跨过 5 次续期。最后复测时内核运行时间已达 400.56 秒，回显和数据比对仍通过。[脱敏实测记录](../../reports/device-watchdog-20261210.json)

按键返回后，原 recovery 报告一处持久缓冲区无效。两次读取已挂载的 pstore 均为空，备用日志也未找到诊断标记。因此本轮没有重启后可供交叉验证的 CRC 记录。上表来自重启前实时保存的 ADB、sysfs 和主机计时结果。

## 从断连定位到硬件计时器

[前一轮 USB 实测](../../reports/device-usb-adb-20261210.json)中，Windows 两次发现设备约相隔 48 秒。断连前读到的内核运行时间为 28.14 秒，重连后为 6.36 秒。相邻枚举的间隔还包括引导和重新认证前的等待，不能直接用作硬件超时值。按键返回 Fastboot 后看到的启动原因也不能单独解释前一次自动复位。

原厂配置启用了 `CONFIG_MTK_WATCHDOG_COMMON_V2`。实测设备树中的 `/toprgu@10007000` 与 [原厂 v2 寄存器定义](https://github.com/realme-kernel-opensource/realme_X7_X7Pro_X7ProExtreme_X7-5G_Q2Pro_V15_V5_Q2_Narzo30pro-5G_7-5G-AndroidS-kernel-source/blob/f0c2afc4d8aa699bacae223bf7506d6912e08da6/drivers/watchdog/mediatek/wdt/common/wdt_v2/mtk_wdt.h)对应。[原厂超时代码](https://github.com/realme-kernel-opensource/realme_X7_X7Pro_X7ProExtreme_X7-5G_Q2Pro_V15_V5_Q2_Narzo30pro-5G_7-5G-AndroidS-kernel-source/blob/f0c2afc4d8aa699bacae223bf7506d6912e08da6/drivers/watchdog/mediatek/wdt/common/wdt_v2/mtk_wdt_v2.c#L218-L242)把秒数乘以 64，再将最多 2047 个计数写入 LENGTH 的第 15 至 5 位。单阶段的标称时长为计数除以 64。复位行为还取决于实际模式和固件配置。

## 本次接管范围

[设备树适配](usb-device-fdt.h)仅用于已核验的 USB 真机构建。它检查 TOPRGU 原节点的兼容串、地址范围、中断和状态，再为该节点选择[专用驱动](inherited-watchdog.c)。其余诊断配置不注册该驱动。覆盖原命令行前只保留启动原因类别，未知、重复或畸形输入记为 0。类别 1 至 6 分别表示普通重启、看门狗、内核异常、电源键、USB 和硬复位。该值描述进入当前内核前的启动原因。

驱动先读取 MODE、LENGTH、STATUS 和原始 COUNTER。只有原定时器已经开启且标称单阶段时长至少为 1 秒，才将其作为 `WDOG_HW_RUNNING` 设备注册给 Linux。每次续期都复核使能位和原计数设置。唯一的硬件写操作是写入原厂定义的 RESTART 续期值。驱动不改模式、时长、复位路由、保留寄存器或 PMIC，不清除复位状态，也不提供关闭计时器的操作。原始 COUNTER 读数仅作交叉检查。

[固定版本的 watchdog 核心](https://android.googlesource.com/kernel/common/+/846dd6f9b6c61b6aa95e141455ce8f0ea44b29ef/drivers/watchdog/watchdog_dev.c)对启动时已运行的硬件立即安排一次续期。此构建将报告的超时向下取整到秒，核心随后按该时长的一半安排续期。`CONFIG_WATCHDOG_OPEN_TIMEOUT=0` 允许内核在用户空间接管前持续服务。诊断 PID 1 不打开看门狗设备。即使 ADB 无流量，只要内核工作线程仍在运行，计时器也可继续获得服务。

这项安排用于短时接线诊断。它不能检测所有用户空间卡死。移植到完整 Android 时，还要定义用户空间接管、休眠、异常复位和热管理策略。

## 只读复核

```sh
adb -s RMX2121DIAG shell cat /proc/uptime
adb -s RMX2121DIAG shell 'cat /sys/bus/platform/drivers/rmx-inherited-toprgu/*/handoff'
adb -s RMX2121DIAG shell 'cat /sys/class/udc/*/state'
```

`handoff` 中的 `mode`、`length`、`status`、`initial` 来自接管前。对照 `live_mode`、`live_length`、`pings` 和当前运行时间即可检查配置是否保持、续期是否继续。读取该文件不会触发续期。不要为观察状态打开 `/dev/watchdog`，打开会把续期责任转交给用户空间。

持久控制台沿用 [CRC 记录解码器](../usb-gadget/recover_stages.py)。`wd-pings` 只记录第 1、5、12 次续期，避免持续占用日志空间。多次读到相同的 ADB 序列名不能证明连接连续。验收还要固定主机 transport ID、检查内核运行时间增量与主机经过时间一致，并在空闲前后核对传输内容。

## 复测连续连接

在已经运行该诊断镜像、主机密钥匹配的情况下，从仓库根目录执行以下命令。输出文件需使用新路径，原始记录只保存在本机。测试期间保持接线，并关闭其他会主动发送 Shell 命令的工具。当前诊断 ADB 同时只支持一条 Shell 流。

```sh
python3 bringup/usb-gadget/observe_usb_stability.py --adb adb ../observations.jsonl
python3 bringup/usb-gadget/check_usb_stability.py ../observations.jsonl
```

[采样程序](../usb-gadget/observe_usb_stability.py)在认证后开始计时，固定一个连接，核对驱动、UID、内核运行时间、中断和看门狗状态。每轮传输包含主机生成的随机文本摘要、8192 字节全零响应和等长递增图样。中间约 90 秒只查询主机 ADB 服务。若枚举阶段服务尚未响应，程序可在正式计时前继续等待。计时开始后出现超时或连接变化即停止。

[独立复核](../usb-gadget/check_usb_stability.py)要求至少 300 秒运行时间增量、空闲区间、同一连接、成功的传输和符合预期的续期频率。未启用 `CONFIG_PROC_SYSCTL` 时没有可用的内核 boot ID，改用主机经过时间与手机运行时间的连续性检查。该检查不测峰值吞吐量，也不能覆盖休眠和拔插。
