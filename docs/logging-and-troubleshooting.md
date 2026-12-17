# 日志持久化与排障

[返回 README](../README.md)

本文档说明自编译 UEFI、`fastboot boot` 与内核早期 `ramoops` 日志在保留内存和 `logfs` FAT12 分区中的持久化布局、刷盘流程及导出方式。

## 1. 热重启保留内存窗口（`Kernel Log`: `0xF3000000..0xF3200000`, 2 MiB）

该窗口定义于 `PlatformMemoryMapLib.c`，避开原厂 FDT `/reserved-memory`、DXE Heap 与显示保留区。`BootLinux.c` 始终会在内核 DTB `/reserved-memory/pakala_ramoops@f3000000` 注入 2 MiB `no-map` 节点保护整段内存，确保热重启期间 UEFI 环形日志 `LIVE_RING` / `PREV_RING` 不被 Linux 覆盖；至于是否使用前 `1 MiB` 作为早期内核 `ramoops`，由 `misc` 中的 `oem record-early-klog <0|1>` 持久化开关控制：

- 默认关闭（`record-early-klog 0`）：不向 `cmdline` 注入 `ramoops.*` 参数，直接保留原厂 `/soc/qcom_ramoops`（`0xC2000000`，由 `qcom_dynamic_ramoops.ko` 驱动并支持 ECC 与 `pmsg`），彻底避免与原厂节点的 `-EEXIST` 冲突及早期的同步控制台开销。
- 按需开启（`record-early-klog 1`）：向 `cmdline` 注入下方 `0xF3000000` 的 `ramoops.*` 参数，并在 FDT 中将 `/soc/qcom_ramoops` 的 `status` 设为 `"disabled"` 消除冲突，即可记录内核 `t=0.000s` 起的完整早期控制台与 Oops/Panic 日志并由 UEFI 归档到 `\KERNEL\`。

| 物理地址区间 | 大小 | 用途 |
| --- | --- | --- |
| `0xF3000000 .. 0xF30BFFFF` | `6 × 128 KiB` | Linux `ramoops` dmesg / Oops / Panic 记录槽位（`record-early-klog 1` 时启用） |
| `0xF30C0000 .. 0xF30FFFFF` | `256 KiB` | Linux `ramoops` 控制台环形日志区（`record-early-klog 1` 时启用） |
| `0xF3100000 .. 0xF310FFFF` | `64 KiB` | UEFI `MU_RING_LOG` 实时镜像（`LIVE_RING`, `'MULG'`） |
| `0xF3110000 .. 0xF311FFFF` | `64 KiB` | 上一轮 UEFI 异常/未落盘日志冻结区（`PREV_RING`, `'PLOG'`） |

## 2. `logfs` FAT12 分区目录布局

`LinuxLoaderLib.c` 通过 `gEfiLogFSPartitionGuid` 与 GPT 标签 `logfs` 严格定位 LUN4 上的目标分区，不重格式化、不修改根目录原厂文件，并在 `WriteTruncatedLogFsFile` 中先截断旧文件再写入、强制保留至少 `1 MiB` 剩余空间：

| 路径 | 轮转策略 | 说明 |
| --- | --- | --- |
| `\UefiLog0..9.txt` | 原厂管理（只读不改） | 原厂 PBL / XBL / ABL 轮转日志 |
| `\FASTBOOT\FBLOG0..7.TXT` | 8 槽位轮转（索引 `\FASTBOOT\INDEX.TXT`） | 当次启动 `MU_RING_LOG`（SEC → DXE → BDS → `LinuxLoader` / `fastboot boot`） |
| `\FASTBOOT\PREVLOG.TXT` | 覆盖单文件 | 热重启后从 `PREV_RING` 抢救的上一轮未正常退出的 UEFI 日志与异常寄存器/栈回溯 |
| `\KERNEL\KLOG0..3.TXT` | 4 槽位轮转（索引 `\KERNEL\INDEX.TXT`） | `record-early-klog 1` 时从 `0xF30C0000` 归档的内核早期启动日志 |
| `\KERNEL\KPANIC.TXT` | 覆盖单文件 | `record-early-klog 1` 时提取的最近一条内核 Oops / Panic 记录 |

## 3. 刷盘时机与接力落盘流程

- TPL 安全与增量 D-Cache 回写：`FlushMuRingLogToLogFs` / `FlushPrevLogsToLogFs` 仅在 `CurrentTpl <= TPL_CALLBACK` 时执行（仅 `TPL_APPLICATION` 允许 `ConnectController`），并带有重入保护；`FrameBufferSerialPortLib.c` 在 `MuRingLogWrite()` 中仅对头部 64 字节和本次写入偏移区间做增量 `WriteBackDataCacheRange()`，减少逐字符写入开销。
- 屏幕输出与落盘解耦：PrePi 与 DXE 启动阶段默认不绘制屏幕文本日志（粒度 2，用于保留原厂开机 Logo），进入 `LinuxLoader` 后按 `misc` 中 `oem toggle-log-display <0|1>` 的持久化状态决定是否开启屏显；即使处于静默或关闭状态，`MuRingLogWrite` 仍全程正常写入 `UEFI RESV`、`LIVE_RING` 并归档至 `logfs`，致命 CPU 异常仍通过 `SerialPortWriteCritical` 在屏幕输出。
- 接力落盘流程：
  1. `InitializationUtils.c` 在 `PrePi` 最早期、初始化 `UEFI RESV` 之前检查热重启后残留的 `LIVE_RING`（`'MULG'` 且非空）：若上一轮未完成正常落盘退出（如发生同步异常或 `ExitBootServices()` 内部卡死触发热重启），先将 `LIVE_RING` 冻结复制到 `PREV_RING`（`'PLOG'`），再清零重建本轮的 `LIVE_RING` 与 `UEFI RESV`。
  2. `LinuxLoader.c` 在初始化完成后先调用 `FlushPrevLogsToLogFs()` 归档 `PREV_RING` 与（若启用）`0xF3000000` 内核 `ramoops`；正常引导 Android 时不在中间阶段重复写 `logfs`，仅在最终退出路径统一落盘（进入 Fastboot UI 时 `fastboot-init`，引导 ESP 时 `boot-esp`，错误退出时 `boot-linux-exit`，正常跳转内核或复位的最后关头由 `ShutdownServices.c` 执行 `exit-bs` / `reboot` / `shutdown`；`FastbootCmds.c` 仍保留 `cmd-boot-start` / `cmd-boot-auth` / `cmd-boot-fail`）。
  3. 正常启动跳转内核路径会在 `FlushMuRingLogToLogFs("exit-bs")` 之后先获取 `LIVE_RING` 物理地址，待 `gBS->ExitBootServices()` 成功返回后再通过 `SealLiveMuRingLogAt()` 将其魔数密封为 `'MSLD'`（`reboot` / `shutdown` 路径则在 `FlushMuRingLogToLogFs()` 成功写盘后直接密封）；`FrameBufferSerialPortLib.c` 在识别到 `'MSLD'` 后不再重建或追加 `LIVE_RING`，从而既保留 `ExitBootServices()` 自身异常时的现场抓取能力，又防止回调期间的串口收尾日志在下次开机误触发覆盖 `PREVLOG.TXT`。

## 4. 导出日志与 900E 内存转储

- 导出 `logfs` 日志：热重启回到本 Fastboot 后，直接执行 `fastboot fetch logfs logfs.img` 拉取完整分区镜像（`fetch` 已默认放行，详见 [Fastboot 扩展命令与安全门控](fastboot-commands.md)）。拉取完成后，可使用 [scripts/extract_logfs.py](../scripts/extract_logfs.py) 解析 FAT12 镜像并提取其中的 `\FASTBOOT\` 与 `\KERNEL\` 等日志目录（默认读取 `logfs.img` 并输出至 `logfs_out`，也可通过位置参数和 `-o` / `--output` 指定输入镜像与输出目录）：

  ```powershell
  python scripts/extract_logfs.py
  python scripts/extract_logfs.py path/to/logfs.img -o path/to/out_dir
  ```
- 900E 内存转储：若设备进入高通 900E Sahara 转储模式，可使用 `scripts/sahara_900e_dump.py` 配合排障收集内存转储。
