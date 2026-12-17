# 平台适配与底层补丁

[返回 README](../README.md)

本文档记录 Lenovo Legion Tab Y900 13"（`TB522FU` / `mojito`）在 Qualcomm SM8750（`Pakala`）平台上的硬件规格、内存布局、帧缓冲显示与 Post-ABL DXE 驱动兼容性补丁细节。

## 目标硬件与镜像规格

- 机型 / 代号：Lenovo Legion Tab Y900 13" / `TB522FU`（`mojito`）
- SoC / 平台：Qualcomm SM8750（`Pakala`）
- 内存 / 存储：12 GB LPDDR5X + UFS
- 显示面板：`3840x2560` BOE NT36536E Dual-DSI Video-Mode LCD（`Panel_mojito_boe_nt36536e_38_dvt2.xml` 等）
- Boot 镜像格式：Android Boot Image v4（携带 `BootShim` 与 LZMA 压缩的 `SM8750_EFI.fd`，产物为 `output/uefi_tb522_nosb_v4.img` 与 `output/SM8750_EFI_TB522_NOSB.fd`）

## 12 GB 内存映射与 `SecProtocolFinderLib`

`PlatformMemoryMapLib` 中的物理内存区域已对齐 TB522FU 原厂 UEFI 布局：

| 区域名称 | 起始地址 / 大小 | 说明 |
| --- | --- | --- |
| `Global SYNC` | `0x82600000` | 全局同步保留区 |
| `FD Reserved I` | `0xA7000000` | 固件描述符保留区 |
| `DBI Dump` | `0xB81C0000` | DBI 异常转储保留区 |
| `DXE Heap Low` | `0xBD930000`（`0x046D0000`） | 低于原厂 `ramoops` 窗口的 DXE 堆扩展区 |
| `Qcom Ramoops` | `0xC2000000`（`768 KiB`） | 原厂 `/soc/qcom_ramoops` 非缓存保留区（避免 DXE 堆/缓存写入破坏 ECC） |
| `DXE Heap` | `0xC20C0000`（`0x15F40000`） | DXE 阶段主堆与栈所在内存 |
| `Kernel Log` | `0xF3000000`（`2 MiB`） | 热重启 UEFI 环形日志与按需 Linux `ramoops` 共享保留窗口 |
| `Display Reserved` | `0xFC800000` | 显示帧缓冲保留区 |
| `UEFI FD` | `0xFF300000` | UEFI 固件镜像加载区 |

同时修复了 `SecProtocolFinderLib` 中的 40 字节 TE（Terse Executable）RVA 协议扫描逻辑，确保 SEC 阶段能够正确定位并发布原厂 DXE 协议。

## `3840x2560` 帧缓冲日志与显示输出

- `FrameBufferSerialPortLib`：针对 `3840x2560` 高分辨率面板提供自适应 3 倍字体缩放、按行滚动清除以及 D-Cache 回写。
- 共享 `FBCON_WINDOW` 区域控制：进入 Fastboot UI 后将日志输出限定在屏幕下 1/3 区域（避免遮挡上方的 `Device Info` 信息），退出 Fastboot 启动 ESP 时恢复全屏输出。
- `SimpleFbDxe`：移除启动时的清屏操作以避免闪烁或抹除前期画面，并在帧缓冲更新路径加入 `WriteBackDataCacheRange()` 确保显示缓存一致性。

## Post-ABL DXE 二进制兼容性补丁（共 7 个驱动）

由于自编译 UEFI 通过 Android Boot Image v4 在原厂 ABL 之后接管运行（Post-ABL），部分原厂二进制 DXE 驱动若重复执行硬件初始化或释放外设状态会导致异常，因此对以下 7 个驱动实施了二进制兼容性补丁（不包含 `GlinkDxe`）：

- `ClockDxe.efi`（`@0x427c -> 13000014`）：跳过 `Clock_DriverInit` 末尾的 SM8750 CESTA（`disp_cesta` `/soc/cesta@af27000`）重初始化循环，避免清除 ABL 留下的显示硬件投票导致灰屏。
- `SPMIDxe`、`PmicDxe`、`QcomWDogDxe`、`UFSDxe`、`UsbConfigDxe`：跳过 `ExitBootServices` 之后的二次 IOMMU / 外设初始化，并保留 USB 与 UFS 控制器状态以供后续内核或 ESP 使用。
- `PmicDxe.efi` 与 `QcomChargerDxeLA.efi`（电池电压读取与 `ChargerExDxe` 支持）：为保留 `PmicDxe` 的只读 PMIC/SPMI 写保护补丁（`@0x13570` 与 `@0x1d77c`），将 `pm_chg_get_vbatt`（`@0x14388`）重定向到基于只读 I2C 的 Mitsumi MM8013 电量计读取函数（`fg_mm8013_init` `@0x1c91c` 与 `fg_mm8013_get_vbat` `@0x1c988`），并去除 `fg_mm8013_get_vbat` 内的冗余调试输出调用（`@0x1c9f8`）；同时修改 `QcomChargerDxeLA.efi`（`@0xc5ac` / `@0xc5b4`）跳过依赖 SPMI 写的 `BATT_THERM` ADC 查询并返回常量 `25` °C，使 `ChargerExDxe` 能在无 SPMI 写权限的 Post-ABL 环境下提供只读电压与刷机电压阈值判断（`3150 mV`）。

> [!CAUTION]
> 请勿随意移除 `SPMIDxe` / `PmicDxe` 的启动期写保护补丁或修改未验证的电源管理配置，**错误的电源管理或 PMIC 寄存器写入可能导致供电异常甚至永久损坏设备硬件**。
>
> 由于 `QcomChargerDxeLA.efi` 的 `BATT_THERM` 温度采样已被补丁替换为恒定返回 `25` °C，Post-ABL UEFI / Fastboot 运行期间软件层无法感知真实电池温度，UEFI 阶段的软件过温与低温充电保护处于失效状态。**严禁在高温、低温、散热不良或无人值守状态下长时间停留在 Post-ABL UEFI / Fastboot 界面连接电源或充电，否则可能因电池异常发热引发鼓包、热失控起火、永久损坏硬件甚至造成人身伤害事故**（引导进入操作系统内核或重启回原厂 ABL 后将恢复由各自驱动接管温控）。
