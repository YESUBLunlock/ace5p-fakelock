# 启动流程、菜单与分区状态管理

[返回 README](../README.md)

本文档说明 BDS 启动链路、Fastboot 菜单与默认系统切换、EDL 暖重启、`misc` 持久化标志、VerifiedBoot 状态读取、联想 GSN/PSN 与区域标识以及 A/B 槽位重试计数保护的实现机制。

## BDS 与 Fastboot 菜单启动链路

BDS 阶段移除了多余的启动项，直接引导 `LinuxLoader.efi`，进入带有 `Boot to ESP`（`\EFI\BOOT\BOOTAA64.EFI`）选项的 Fastboot UI。菜单顶部的提示语为 `Post-ABL Fastboot (PABL-FB) for TB522FU by WASDDestroy (with Gemini 4 Series and DeepSeek v4.1 Flash)` / `Volume up/down to browse menu, Power to select`，其中 `DrawUI.c` 通过 `DrawMenuWithColorSpans()` 结合 `ColumnInfoArray` 对 `Gemini` 按字符执行 `#4796E3` 到 `#9177C7` 的逐字 RGB 渐变重绘，并对 `DeepSeek` 使用 `#4D6BFE` 纯色重绘。

## 定向 `PM_PON_SOFT_SPARE`（`PMK8550 SDAM_2 0x7148`）写入

为使 `Reboot to ABL` 与 `fastboot reboot bootloader` 能够真正冷重启进入原厂 ABL Fastboot，实现采取了最小化定向写入策略：

- 保留 `SPMIDxe` / `PmicDxe` 启动期的全部 PMIC 写屏蔽补丁不动。
- 仅在 `ShutdownServices.c` 的 `RebootDevice()` 即将重启前，通过未修改的 `gQcomSpmiProtocolGuid`（`ReadLong` / `WriteLong`）按需写入 `PMK8550 SDAM_2` 地址 `0x7148`（仅操作 `bits[7:1]`，保留 `bit 0`）。
- 当执行 `NORMAL_MODE`（`Reboot to Post-ABL Fastboot` / `fastboot reboot`）且对应位域已清零时，不产生额外的 SPMI 写操作。

> [!CAUTION]
> **请勿移除启动期 PMIC 写屏蔽补丁或向未验证的 PMIC / SPMI 寄存器执行写操作，错误的电源管理寄存器写入可能导致供电异常或永久损坏设备硬件。**

## Reboot to EDL（`EfiResetPlatformSpecific` 暖重启进入高通 9008）

Fastboot APP 支持直接通过 UEFI 平台特定复位流程暖重启进入高通 9008（EDL）下载模式，且与联想 Android 侧策略保持一致，在锁定态与解锁态下均不设额外门控：

- 触发入口：在 Fastboot 菜单中选择 `Reboot to EDL`（`DrawUI.h` 中定义 `REBOOT_EDL`，由 `FastbootMenu.c` 呈现、`MenuKeysDetection.c` 分派），或在主机端执行 `fastboot oem reboot-edl`（`FastbootCmds.c` 中的 `CmdOemRebootEdl`，命令速查见 [Fastboot 扩展命令与安全门控](fastboot-commands.md)），两条路径统一调用 `RebootDevice(EMERGENCY_DLOAD)`。
- Fastboot 与 `ResetRuntimeDxe` 调用链路：
  - `ShutdownServices.c` 在 `RebootReason == EMERGENCY_DLOAD` 时跳过 `PM_PON_SOFT_SPARE`（`0x7148`）写入，等待未完成的刷写结束并将环形日志刷盘至 `logfs` 后，调用 `gRT->ResetSystem(EfiResetPlatformSpecific, EFI_SUCCESS, StrSize(L"EDL"), L"EDL")`。
  - 原厂 `ResetRuntimeDxe.efi` 匹配 `L"EDL"` 后，经 `UEFI Config Lib` 从 `PlatformConfigurationMapLib.c` 读取 `DloadCookieAddr`（`0x01FD9000`，对应 SM8750 `TCSR_BOOT_MISC_DETECT`），直接通过 `smc #0` 调用 `TZ_IO_ACCESS_WRITE_ID`（`0x02000502`）清除旧 dump 标志并写入 `0x1`（`bit 0`，EDL 模式标志），同时调用 `TZ_CONFIG_HW_FOR_RAM_DUMP_ID`（`0x02000109`，非调试机返回失败时仅记录日志而不中断流程）。
  - 随后 `ResetRuntimeDxe` 执行 `ExitBootServices()` 并发起暖重启 `SMC 0xC3000922`（若意外返回则拉低 `MPM_POWER_STATE_HOLD` 兜底）。
- Post-ABL 量产态 EL2 / EL3 放行机制：
  - 原厂 Hypervisor（EL2）快速透传白名单明确放行 `0x02000601`、`0x02000502`、`0x02000109` 与 `0x03000922`（对应 `0xC3000922`）。
  - TrustZone（EL3）IO 写白名单对 `0x01FD9000` 无条件放行，不依赖调试熔丝，也不受 Post-ABL Milestone 阻断；值过滤逻辑在量产态仅屏蔽 `0x10`（900E 完整转储）与 `0x20`（Minidump），完整保留 `bit 0`（`0x1` EDL）。
  - TrustZone 处理 `0x03000922` 时会校验 `([0x01FD9000] & 0x1) != 0`，校验通过后调用 `PSCI64 SYSTEM_RESET2`（`0xC4000012`，`reset_type = 0x80000000`）执行暖重启，保留 `TCSR_BOOT_MISC_DETECT` 中的 EDL 标志供 PBL / XBL 直接进入高通 9008 模式。
- 兼容性与退出说明：`ResetRuntimeDxe` 内部会尝试通过 `PmicPwrOnProtocol` 清零重启原因，受启动期 PMIC 写屏蔽补丁影响时仅输出告警日志，不影响进入 9008；进入 9008 模式本身不改写任何闪存分区，若误触发，长按电源按键 + 音量下按键约 10 至 15 秒即可硬复位退出。

## `misc`（`+0x1000` Vendor Bootloader 块）持久化与一次性标志

在 UFS `misc` 分区偏移 `0x1000`（LBA 1）存放独立配置块，与 `0x0000` 的 AOSP BCB 及 `0x8000` 的 Virtual A/B 区域完全隔离：

- 数据格式：带有 `'PABL'` 魔数与 CRC32 校验。
- 持久化默认启动目标：保存 `Toggle Primary Boot OS` 设置，在 `Post-ABL Fastboot`（`0`）、`UEFI ESP`（`1`）与 `Android (Trailing Boot)`（`2`）三种模式之间循环切换（向后兼容旧版 0/1 布局）。
- 持久化屏幕日志开关：`DisableScreenLog`（位于原 `Reserved[20]` 首字节，向后兼容全 0 旧布局），由 `fastboot oem toggle-log-display <0|1>` 读写；PrePi 与 DXE 阶段通过 `FbConInitSilentBoot()` 默认保持屏显静默以保留原厂开机 Logo（仍写入 `MU_RING_LOG`），`LinuxLoader` 连接块设备后读取 `misc` 决定是否开启屏显（开启前先通过 `BackUpBootLogoBltBuffer()` 备份原厂开机 Logo，避免 `fastboot boot` 还原出旧日志画面），严重异常输出（`SerialPortWriteCritical`）及 `logfs` 归档不受屏蔽影响。
- 持久化早期内核日志开关：`RecordEarlyKlog`（紧随 `DisableScreenLog`，向后兼容全 0 旧布局，默认 `0`），由 `fastboot oem record-early-klog <0|1>` 读写；为 `0` 时使用原厂 `/soc/qcom_ramoops` 避免冲突，为 `1` 时注入 `0xF3000000` `ramoops` 参数并在 DTB 中禁用 `/soc/qcom_ramoops` 以启用 `\KERNEL\` 早期日志录制。
- 一次性菜单停留标志：供 `Reboot to Post-ABL Fastboot` 与 `fastboot oem reboot-post-abl` 使用；进入 `LinuxLoader` 后立即消费并清零该一次性标记，平时保持只读不写。
- 启动行为：当默认启动目标设为 `UEFI ESP` 或 `Android (Trailing Boot)` 时，正常开机或执行 `fastboot reboot` 将自动引导对应目标；通过菜单 `Reboot to Post-ABL Fastboot`、`fastboot oem reboot-post-abl` 或开机按住 `Vol Down` 可停留在 Fastboot 菜单；选择菜单 `START`、`Boot to ESP`、`Boot to Android`、`Recovery mode` 或执行 `fastboot continue` / `fastboot oem boot-android` / `fastboot oem boot-recovery` 可立即引导目标系统。
- Recovery 判定与接力规则：由于原厂 ABL 在启动时会消费并清零 `PM_PON_SOFT_SPARE` 中的重启原因，Post-ABL Fastboot 除解析 `misc` 偏移 `0` 的 BCB（`RecoveryInit()`）外，还通过 `IsStockAblRecoveryHandoff()` 检测原厂 ABL 传递的 `/chosen` bootconfig / cmdline（未包含 `androidboot.force_normal_boot=` 且非 `androidboot.mode=charger` 时判定为 Recovery 启动）。只要检测到进入 Recovery 且未按住 `Vol Down` 或触发 `oem reboot-post-abl`，无论 `primary-boot-os` 当前是否为 `fastboot`，均自动清理 `BootIntoFastboot` 并直接通过 `BootFromTrailingKernel(IntoRecovery=TRUE)` 引导（在 `BootImg` v3/v4 无独立内核时自动拼接 `vendor_boot` 与 `recovery` 分区 ramdisk），失败时退回 Fastboot UI；在 Fastboot 菜单中选择 `Recovery mode` 或执行 `fastboot oem boot-recovery` 亦可免重启直接拉起上述流程。

## `misc`（`+0x2000` 更新提示块）、版本透传与开机提示横幅

在 UFS `misc` 分区偏移 `0x2000`（LBA 2，与 `0x0000` BCB、`0x1000` `POST_ABL_MISC_CFG` 及 `0x8000` Virtual A/B 物理隔离）存放 128 字节 `PABL_UPDATE_HINT` 结构体，由 Android 侧 `pabl_otad` 写入、PABL-FB 启动阶段严格只读解析：

- 结构体布局（小端，共 128 字节）：
  - `+0x00`（4 B）：`Magic`（`'PABU'` / `0x55424150`）
  - `+0x04`（2 B）：`StructVersion`（当前为 `1`）
  - `+0x06`（2 B）：`Flags`（`bit 0` 为 `PABL_UPD_FLAG_ENABLED`，`bit 1` 为 `PABL_UPD_FLAG_MODULE_UPD`）
  - `+0x08`（4 B）：`LatestPablVerCode`（远端最新 PABL-FB 线性提交计数版本号）
  - `+0x0C`（4 B）：`DismissedVerCode`（用户已忽略的版本号）
  - `+0x10`（4 B）：`LatestModVerCode`（远端模块版本号）
  - `+0x14`（4 B）：`CheckedUnixTime`（检查时间戳）
  - `+0x18`（32 B）：`LatestPablVerName`（NUL 结尾 ASCII 字符串）
  - `+0x38`（32 B）：`LatestModVerName`（NUL 结尾 ASCII 字符串）
  - `+0x58`（36 B）：`Reserved`
  - `+0x7C`（4 B）：`Crc32`（对前 124 字节计算的 IEEE CRC32）
- 版本号与版本名生成规则：版本名读取仓库根目录 `VERSION`（强制匹配 `vx.y.z[-rc1|-rc2|-dev|-beta]`），整数版本号取线性提交计数 `git rev-list --count HEAD`（要求完整仓库历史，禁止浅克隆或 squash merge），由 `scripts/build_pakala.sh` 写入 `FastbootVersionInfo.h`。
- 跨层版本透传：
  - `UpdateCmdLine.c` 在引导内核时注入 `androidboot.pabl_fb.ver_code=<u32>` 与 `androidboot.pabl_fb.ver_name=<str>`（v4+ 写入 bootconfig，兼容 StockABL 透传合并；v0–v3 写入 cmdline）。
  - Fastboot 模式发布只读变量 `pabl-fb-version` 与 `pabl-fb-version-code`，并在检测到有效更新时于 Fastboot 菜单 `PABL-FB Version -` 行以黄色追加 `[Update: <ver> (#<code>)]`。
- 开机启动画面居中提示横幅：
  - 当 `ReadPostAblUpdateHint()` 校验通过、`PABL_UPD_FLAG_ENABLED` 置位且 `LatestPablVerCode > PABL_FB_VERSION_CODE` 且 `DismissedVerCode < LatestPablVerCode` 时，在 `BootFromTrailingKernel()` 正常启动 Android（非 Recovery）恢复开机 Logo 后、进入内核前，调用 `DrawCenteredBootBannerAtPct()` 在屏幕底部 Android 小机器人上方约 76% 高度（`PABL_FB_UPDATE_BANNER_Y_PCT = 76U`）居中绘制黄色 ASCII 提示 `PABL-FB update available: <ver> (#<code>)`。
  - `FastbootMenu.h` 中的实机位置校准开关 `PABL_FB_ALWAYS_SHOW_UPDATE_PROMPT` 默认为 `0`（仅当 `misc+0x2000` 检测到更高版本且未忽略时显示）；若后续调整 `PABL_FB_UPDATE_BANNER_Y_PCT` 需重新校准横幅位置，可临时将其设为 `1` 以在正常开机时常显带 `[Y=76%]` 标记的占位横幅。

## `misc`（`+0x2100` 本地时间锚点）与 Fastboot 深夜刷机提示

由于 `RealTimeClockRuntimeDxe` 链接了虚拟时钟库，且高通 `PmicDxe` 的 `EFI_QCOM_PMIC_RTC_PROTOCOL`（GUID `1b596d0d-481f-cb9b-a305-34826d76c153`）只暴露原始单调秒计数器（不存储时区与 Unix 纪元偏移），在 UFS `misc` 分区偏移 `0x2100`（与 `+0x2000` 更新提示块位于同一 4096 字节扇区内且相互物理隔离、互不覆盖）预留 64 字节 `PABL_RTC_ANCHOR` 结构体，由 Android 侧 `pabl_otad` 在系统时钟就绪后同步、由 PABL-FB 严格只读解析：

- 结构体布局（小端，共 64 字节）：
  - `+0x00`（4 B）：`Magic`（`'PABR'` / `0x52424150`）
  - `+0x04`（2 B）：`StructVersion`（当前为 `1`）
  - `+0x06`（2 B）：`Flags`（`bit 0` 为 `PABL_RTC_FLAG_VALID`）
  - `+0x08`（4 B）：`AnchorRtcRaw`（抓取时刻 PMIC RTC 原始秒数，须非零）
  - `+0x0C`（4 B）：`TzOffsetSec`（抓取时刻系统本地时区相对 UTC 的偏移秒数，合法区间 `[-43200, +50400]`）
  - `+0x10`（8 B）：`AnchorUtcSec`（抓取时刻 Unix UTC 秒数，合法下限 `1700000000`）
  - `+0x18`（36 B）：`Reserved`
  - `+0x3C`（4 B）：`Crc32`（对前 60 字节计算的 IEEE CRC32）
- 推算与安全跳过逻辑：进入 Fastboot 菜单时，PABL-FB 通过 `ReadPostAblRtcAnchor()` 读取并缓存锚点，随后调用 `EFI_QCOM_PMIC_RTC_PROTOCOL.GetTimeValueRaw(0, &CurRtcSec)` 读取硬件 PMIC RTC 实时计数，按 `CurLocalSec = AnchorUtcSec + (CurRtcSec - AnchorRtcRaw) + TzOffsetSec` 计算本地时间。若未检测到有效锚点、CRC 校验失败、RTC 协议不可用、硬件 RTC 读数为 `0`（掉电归零）或发生倒退/跨度异常，则静默跳过，不会显示或误报该提示行。
- 深夜动态提示行为：当推算出的本地小时处于 `00:00` 至 `05:59`（`LocalHour < 6`）时，会在 Fastboot 菜单 `Battery Voltage -` 行下方动态追加一行亮蓝色（`BGR_LIGHTBLUE`，RGB `#4FBFFF`）提示 `Late-night Tip (<HH>:<MM>) - Avoid flashing between 00:00 and 06:00!`，并在主循环每 30 秒设备状态刷新周期内同步更新时间或于跨过 `06:00` 后自动擦除。

## 持久化尾随内核容器布局（`boot_a` / `boot_b` 双段存储）

为在不修改 GPT 分区表的前提下实现 Post-ABL Fastboot 与 Android/Linux 内核在同一 `boot_<slot>` 分区中共存并持久化引导，96 MiB 物理 `boot_a` / `boot_b` 分区采用固定分界布局（`TrailingBoot.h` / `TrailingBoot.c`）：

| 字节偏移区间 | 大小 | 用途 |
| --- | --- | --- |
| `0x000000 .. 0x7FEFFF` | `8 MiB - 4 KiB` | 前置 Post-ABL Fastboot UEFI 镜像（单独刷写尾随内核时保持只读不动） |
| `0x7FF000 .. 0x7FFFFF` | `4 KiB` | `PABL_TRAILING_BOOT_META` 元数据块（魔数 `'PABT'` / `0x54424150`、版本 `1`、负载偏移 `0x800000`、有效大小、头版本、标志位、负载 CRC32、`OrigImageSize` / `OrigVbmetaOffset` / `OrigPartitionSize` 无损还原字段与头 CRC32，其余字节清零） |
| `0x800000 .. PartitionSize` | `88 MiB`（TB522FU） | 剥离尾部零填充后的纯净 `ANDROID!` 尾随内核镜像（含可选紧凑型 `AVB0` VBMeta + 重写 `AVBf` 尾部） |

严格写入前校验与容错机制：

- 槽位前置保护：`FlashTrailingBootImage()` / `FlashTrailingBootImageValidated()` 与 `EraseTrailingBootImage()` 在写入或擦除前读取 `boot_<slot>` 偏移 `0` 的镜像头，要求该槽位已经存放有效且负载终点不超过 `0x7FF000` 的 `ANDROID!` 镜像（即已刷入 Post-ABL Fastboot），防止误操作尚未刷入 Post-ABL Fastboot 的原厂 `boot` 槽位。
- 前段保护与 `boot` / `raw_boot` 隔离：`fastboot flash pabl_fb[_a|_b|_ab]` 调用 `ValidateAndPlanFrontPablImage()` 与 `FlashFrontPablImageValidated()`，严格校验输入镜像负载与对齐后大小均不超过 `PABL_BOOT_META_OFFSET`（`0x7FF000`，且任何超出有效负载的尾部字节必须全零），仅写回前段 `[0x000000, AlignedSize)`（以及未触及 `0x7FF000` 边界时的单扇区边界清零），绝对不触碰 `0x7FF000` 元数据块及 `0x800000..` 的尾随 Android/Linux 内核，并在写入后回读校验元数据块确认尾随内核保持完整。同时，在 PABL-FB 内执行的 `fastboot flash boot[_a|_b|_ab]` 与 `fastboot erase boot[_a|_b|_ab]` 固定重定向至 `kernel_boot` 尾随区并输出 `INFO` 提示（`ValidateAndPlanTrailingBootImage()` 中的 `IsUefiBootShimImage()` 会探测解压后的 `_FVH` UEFI 卷头以拒绝将 PABL-FB 自身写入尾随区，`erase pabl_fb` 亦会被拒绝）；整分区还原或擦除物理 `boot` 分区则显式使用 `fastboot flash raw_boot[_a|_b|_ab]` 与 `fastboot erase raw_boot[_a|_b|_ab]`（`fastboot fetch boot[_a|_b]` 仍直接导出物理 GPT 分区）。
- 尾随区掉电安全擦除：`EraseTrailingBootImage()` 在通过 `VerifyFrontSlotHostsPabl()` 检查后，先清零并调用 `FlushBlocks()` 刷盘 `[0x7FF000, 0x800000)` 元数据区，再分块清零 `[0x800000, PartitionSize)` 尾随区并再次刷盘，全程不触碰前段 PABL-FB。
- 负载、零填充与无损紧凑型 AVB 元数据保留：`ValidateAndPlanTrailingBootImage()` 按 `BootImg` v0–v4 规范精确计算 `PurePayloadEnd`。若输入镜像长度大于 `PurePayloadEnd`，会先检查镜像末尾 64 字节的 `AVBf` footer 魔数以避免对带 AVB 镜像重复扫描整段零填充，仅放行全 `0x00` 填充或末尾 64 字节带有合法 `AVBf` footer 且中间仅包含全零或标准 GKI `AVB0` 签名块的镜像。零填充检测使用 64 字节（8 路 `UINT64`）展开循环单遍扫描非缓存 USB 传输缓冲区；`Crc32StreamUpdate()` 在 AArch64 下启用 ARMv8 硬件 `crc32x` / `crc32b` 指令按 32 字节（4 路 `UINT64`）展开计算。对于带 AVB 的镜像，会保留 `[0 .. OrigSize)` 完整原始有效数据（含 16 KiB GKI `AVB0` 签名块），剥离中间约 60+ MiB 零填充并将原始 `AVB0` VBMeta 块（`<= 1 MiB`）与重写了 `original_image_size = OrigSize`、`vbmeta_offset = OrigSize` 的 64 字节 `AVBf` footer 紧凑拼接在 `OrigSize` 之后落盘，同时在元数据块记录 `PABL_TB_FLAG_AVB_COMPACTED | PABL_TB_FLAG_ZERO_TRIMMED | PABL_TB_FLAG_LOSSLESS_AVB`（`0x0E`）与原始 `OrigImageSize`、`OrigVbmetaOffset`、`OrigPartitionSize`。这既可让 `NoAVB KeyMint` 继续读取真实的 1032 字节公钥、`VBH`（`SHA256(VBMeta)`）与版本/补丁号并与 `/data` FBE 密钥绑定对齐，也允许 Android 侧 OTA 桥接服务随时零冗余地按字节无损还原完整 96 MiB 原厂 `boot.img`；任意未声明的尾部非零字节均直接拒绝并报错。
- 幂等与掉电顺序：写入尾随区并清零负载后一扇区及分区末尾扇区（保证物理 `boot_<slot>` 分区末尾无 `AVBf`）后，最后写入 `0x7FF000` 元数据块；加载引导时校验头 CRC32 与全量负载（含紧凑 AVB 元数据）CRC32，再经 `LoadImageAndAuth()` 与 `BootLinux()` 接力引导。

> [!CAUTION]
> 尾随内核存储格式会剥离 `boot` 分区的 AVB 签名与 `AVBf` footer。**在通过 `boot_<slot>` 恢复写入完整原厂签名镜像之前，切勿执行回锁 Bootloader 操作，否则设备将因校验失败无法启动且可能失去 Fastboot 恢复能力。**

## VerifiedBoot 状态、USB 描述符与联想 GSN / PSN

- VerifiedBoot 与 `devinfo` 只读回退：在 `LinuxLoaderLib.c` 与 `DeviceInfo.c` 中恢复对 `QCOM_VERIFIEDBOOT_PROTOCOL` 的 `VBIsDeviceSecure` 与 `VBRwDeviceState (READ_CONFIG)` 调用；当协议调用失败或 magic 校验不匹配时，只读回退解析 GPT `devinfo` 分区（初始化阶段严格只读，绝不触发 `WRITE_CONFIG`）。
- USB Gadget 描述符：`UsbDescriptors.c` 已切换至联想原厂 / 标准 Android Fastboot USB VID/PID `0x18D1:0xD00D`（厂商 / 产品 / 接口字符串为 `Google` / `Android` / `fastboot`），在 Windows 设备管理器中枚举为标准 `Android Bootloader Interface`。
- 联想 `oemowninfo` 动态读取、Fastboot 暴露与内核参数对齐：`Board.h` / `Board.c`、`FastbootCmds.c`、`FastbootMenu.c` 与 `UpdateCmdLine.c` 支持从 GPT `oemowninfo` 分区只读解析联想扩展信息，保留原始大写 GSN 作为 `serialno` 与 USB `iSerialNumber`，在 Fastboot 中暴露 `getvar gserialno` / `pserialno` / `build.display.id` / `modelname` / `oemowninfo-region`、Fastboot UI 的 `GSerialno -` 与 `PSerialno -` 对齐显示行（并移除无蜂窝基带的 `Baseband Version -` 行以保持总行数不变）、`Oemowninfo Region Info -` 显示行以及只读命令 `fastboot oem oemowninfo-get <field>`（支持全部 13 个原厂字段；当 `oemowninfo` 不可用时自动回退至备用序列号逻辑）。在引导 Android 内核时，`UpdateCmdLine.c` 按原厂 ABL 顺序与格式额外注入 `androidboot.lenovo.psn=`、`androidboot.lenovo.gsn=`、`androidboot.lenovo.wifiaddr=`（`+0x0126` 处 6 字节正序格式化为 `xx:xx:xx:xx:xx:xx`）、`androidboot.lenovo.btaddr=`（`+0x0105` 处 6 字节逆序格式化为 `xx:xx:xx:xx:xx:xx`）与 `androidboot.countrycode=`（`+0x00E4`），在 BootImg v4+ 下写入 bootconfig 并在开启 StockABL 透传时自动去重合并。

## 扩展 `DeviceInfo` 布局、地区锁与 Fastboot 菜单地区显示

### `DeviceInfo.h` 3352 字节扩展布局与联想区域锁字段

在 `DeviceInfo.h` 中将 `DeviceInfo` 结构体在原有 3272 字节（至 `FrsSec[32]` 结束）的基础上向后扩展，使其与 TB522FU 原厂 `LinuxLoader` 的 `3352` 字节（`0x0D18`）结构完全对齐：

- 现有关键字段偏移保持不变：`magic` 位于 `+0x0000`（13 字节），`rollback_index[32]`（32 个 `UINT64`）位于 `+0x0898`（2200 字节处，共 256 字节）。
- 在 `FrsSec[32]` 之后（`+0x0CC8` / 3272 字节处）追加 76 字节联想私有结构 `OemRegionInfo`，其后为 4 字节结构尾部 8 字节对齐填充（总长 `3352` 字节 / `0x0D18`），非 `AUTO_VIRT_ABL` 构建下通过 `STATIC_ASSERT` 在编译期强制校验各偏移与尺寸。

`OemRegionInfo`（`DeviceInfo + 0x0CC8`，76 字节）内部布局如下：

| 相对偏移 | 长度 | 字段名 | 说明 |
| --- | --- | --- | --- |
| `+0x00` | 8 B | `Magic1` | 固定魔数 `LENOVO_REGION_MAGIC1`（`"deadbeef"`） |
| `+0x08` | 4 B | `Version` | 区域锁结构版本号（`UINT32`，合法范围 `< 2`，即 `< LENOVO_REGION_MAX_VER`） |
| `+0x0C` | 16 B | `Region` | NUL 结尾的 3 字符 ASCII 区域码（如 `PRC` 或 `ROW`） |
| `+0x1C` | 8 B | `Magic2` | 固定魔数 `LENOVO_REGION_MAGIC2`（`"beefdead"`） |
| `+0x24` | 40 B | `Reserved` | 保留字节 |

`DeviceInfo.c` 在 `DeviceInfoInit()` 全程保持只读（不调用 `WRITE_CONFIG`），并同步记录实际命中的数据源 `DEVICE_INFO_SOURCE`（`GetDeviceInfoSourceString()` 返回 `"rpmb"`、`"devinfo-part"`、`"defaults"` 或 `"unknown"`）。`ReadOemRegionString()` 的解析规则如下：

- 若 `FirstReadDevInfo` 尚未完成初始化，或 `DevInfoSource != DEVICE_INFO_SOURCE_RPMB`，输出 `"unavailable"` 并返回 `EFI_NOT_READY`。
- 若 `Magic1` 与 `Magic2` 均不匹配，检查整个 76 字节 `OemRegion`：若全为 `0x00` 或全为 `0xFF`，判定 RPMB 可用但尚未写入地区锁，输出 `"unset"` 并返回 `EFI_NOT_FOUND`；若包含非空白数据则判定损坏，输出 `"corrupt"` 并返回 `EFI_COMPROMISED_DATA`。
- 若仅单侧魔数无效、`Version >= 2`、遇到非可打印 ASCII 字符或去除尾部空白后长度不等于 3 字符，输出 `"corrupt"` 并返回 `EFI_COMPROMISED_DATA`。
- 校验通过则输出 3 字符区域码并返回 `EFI_SUCCESS`。

### `oemowninfo` `+0x00E4` 处 `countrycode` 读取逻辑

`Board.h` 与 `Board.c` 新增 `BoardReadLenovoCountryCode()`，复用 `ReadLenovoOemOwnInfoField()` 从裸 GPT 分区 `oemowninfo` 偏移 `0x00E4`（`LENOVO_OEMOWNINFO_COUNTRYCODE_OFFSET`）读取长度 `0x0020`（`LENOVO_OEMOWNINFO_COUNTRYCODE_LEN`，32 字节）的 `countrycode` 字段（例如 `CNXX`）。`ReadLenovoOemOwnInfoField()` 对错误码进行了如下细分以区分异常与空字段：

- 未找到 `oemowninfo` 分区返回 `EFI_NO_MEDIA`；块设备协议缺失或分区尺寸不足返回 `EFI_DEVICE_ERROR`；磁盘读块失败直接透传底层错误码。
- 目标 32 字节字段全为 `0x00` 或全为 `0xFF`（或裁剪空白后为空且区域内仅含 `0x00`/`0xFF`/空白符）时，判定分区正常但该标志位未填写，返回 `EFI_NOT_FOUND`。
- 若字段首字节为 `0x00`/`0xFF` 但后续包含非空白残余，或存在不可打印 ASCII 字符（`< 0x20` 或 `> 0x7E`），返回 `EFI_COMPROMISED_DATA`。
- 成功读取有效 ASCII 字符串则返回 `EFI_SUCCESS`。

### Fastboot 屏幕 `Trailing Boot`、`RPMB Region Info`、`Oemowninfo Region Info` 与 `Battery Voltage` 显示规则

`FastbootMenu.c` 在 `mFastbootCommonMsgInfo[]` 中移除了 Wi-Fi 版 TB522FU 无用的 `Baseband Version -` 行（并将 `Serial Number -` 更名为 `GSerialno -` 与下方的 `PSerialno -` 对齐），同时在 `Primary Boot OS -` 下方加入了 `Trailing Boot -` 状态行，保持总条目数（15 项）不变，不侵入屏幕底部 1/3 日志区：

- `Trailing Boot - <status>`：结合 `ReadTrailingBootMeta()` 与 `InspectNoAvbOemRot()` 展示当前活动槽位尾随内核状态与 OEM 公钥匹配状态，并在执行 `flash` / `erase` / `set_active` / `misc` 变更后通过 `RefreshFastbootTrailingBootInfo()` 原地无闪烁刷新（同步刷新 `Current Slot -` 与 `Primary Boot OS -`）：
  - 绿色（正常）：尾随内核存在且其 `AVB0` 公钥与 OEM 分区公钥匹配，显示 `Trailing Boot - present (<size>, v<hv>), OEM Key: match (<source>)`。
  - 黄色告警（无尾随内核）：当前槽位无尾随内核（或槽位信息不可用）但 OEM 分区公钥已就绪，显示 `Trailing Boot - absent, OEM Key: ready (<source>)` 或 `Trailing Boot - unavailable, OEM Key: ready (<source>)`。
  - 红色告警（公钥不匹配 / 缺失 / 回退 / 异常或元数据损坏）：包括 `mismatch`（尾随内核公钥与 OEM 公钥不一致）、`no-avb`（尾随内核未携带可用 `AVB0` 公钥）、`fallback`（未从 OEM `vbmeta*` 分区解析到公钥而退回 `boot-fallback` 或 `static-fallback`）、`error`（公钥检测失败）以及 `corrupt`（`0x7FF000` 尾随元数据块损坏）。

`mFastbootCommonMsgInfo[]` 末尾的三条只读信息展示（格式 `<Key> - <value>`）中，前两项对应变量同步通过 Fastboot `getvar` 发布（命令详见 [Fastboot 扩展命令与安全门控](fastboot-commands.md)）：

- `RPMB Region Info - <value>`：调用 `ReadOemRegionString()`：
  - 返回 `EFI_NOT_FOUND`（RPMB 正常可用，但未检测到地区锁信息）：打印错误日志 `"No region lock info detected in RPMB, this is abnormal!"`，屏幕显示 `unknown`。
  - 返回其他错误（`EFI_NOT_READY` 表示 `DevInfoSource != rpmb`，`EFI_COMPROMISED_DATA` 表示魔数损坏、版本 `>= 2` 或非 3 字码）：信息不具备诊断意义，屏幕统一显示 `unavailable` 以与 `unknown` 区分。
  - 返回 `EFI_SUCCESS`：屏幕显示解析出的三字码（例如 `PRC`、`ROW`）。
- `Oemowninfo Region Info - <value>`：调用 `BoardReadLenovoCountryCode()`：
  - 返回 `EFI_NOT_FOUND`（标志位为空，如全 `\0` 或全 `0xFF`）：屏幕显示 `unknown`。
  - 返回其他错误（如找不到分区、读盘失败、字段损坏）或输出字符串为空：屏幕显示 `unavailable`。
  - 返回 `EFI_SUCCESS`：屏幕显示正常解析的 `countrycode` 字符串（例如 `CNXX`）。
- `Battery Voltage - <value>`：通过 `gChargerExProtocolGuid` 读取当前电池电压与刷机安全阈值（支持在 Fastboot 主循环空载阶段每 30 秒自动检测并在数值或颜色变化时原地无闪烁刷新，避免驱动调试日志刷屏，且与底部 1/3 日志窗口之间保留清晰间距）：
  - 若支持 `EFI_CHARGER_EX_PROTOCOL.IsPowerOk`：显示 `Battery Voltage - <curr> mV (Critical: <req> mV, OK)`（绿色）或 `Battery Voltage - <curr> mV (Critical: <req> mV, LOW, use EDL or leave Stock Fastboot/PABL-FB mode immediately)`（红色）。
  - 若回退至 `GetBatteryVoltage`：显示 `Battery Voltage - <curr> mV`（白色）。
  - 若协议不可用或读取失败：显示 `Battery Voltage - unavailable`（黄色）；`TargetBatterySocOk()` 在遇到读错时会记录告警并放行刷入，避免因只读传感器读错意外阻断 Fastboot 刷机恢复。
- `Late-night Tip (<HH>:<MM>) - ...`（仅当有效 RTC 锚点与 PMIC RTC 推算出的本地时间处于 `00:00` 至 `05:59` 时动态追加）：位于 `Battery Voltage -` 行下方，以亮蓝色提示用户避免在深夜疲劳时段刷机，并在每 30 秒刷新周期内动态更新或跨过 `06:00` 时自动隐藏；未写入锚点或硬件 RTC 归零时静默跳过。

> [!CAUTION]
> Fastboot 界面的 `Battery Voltage` 与 `OK` / `LOW` 状态仅反映基于只读 I2C 电量计的电压阈值判断（`3150 mV`）；由于 `QcomChargerDxeLA.efi` 在 Post-ABL 环境下跳过 `BATT_THERM` ADC 查询并恒定返回 `25` °C，UEFI 阶段不具备软件电池过温/低温监测与保护能力。**请勿在高温、低温、散热受阻或无人值守状态下长时间停留在 Post-ABL Fastboot / UEFI 界面连接电源或充电，以免发生电池过热、鼓包、永久硬件损坏或人身伤害事故**。

## A/B 槽位重试计数保护（`PartitionTableUpdate`）

原厂 `abl` 在每次正常引导自编译 `boot` 时都会扣减 LUN4 GPT 中的 `RetryCount`，若未及时标记成功，连续重启 7 次后将耗尽重试计数并触发切槽或退回官方 Fastboot。为此做了如下修复：

- 恢复 `PartitionTableUpdate.c` 中 `IsUpdatePartitionAttributes()` 的 GPT 属性写回开关，并修复循环内的 `MaxHandles` 重置问题。
- 在 `LinuxLoader` 启动时调用 `MarkCurrentSlotSuccessful()`，仅当当前活动槽位已处于已验证态（`Successful == 1`）时，自动将 LUN4 主/备 GPT 属性维持为 `Successful=1`、`RetryCount=7`、`Unbootable=0`（防止反复重启耗尽重试次数被动切槽）。
- 当检测到当前槽位处于 Virtual A/B OTA 后首次启动的待验证态（`Successful == 0`）时，`MarkCurrentSlotSuccessful()` 主动保持只读并保留 `Successful=0` 与原有 `RetryCount` 不变，将最终标记成功与快照合并交由 Android 侧 `update_engine` / `update_verifier` 完成；若新槽引导失败，XBL / ABL 原生 A/B 自动回滚机制可正常接管退回旧槽。
- 该操作保持幂等：当活动槽位属性已满足上述状态或处于待验证态时，不产生额外的磁盘写入。
