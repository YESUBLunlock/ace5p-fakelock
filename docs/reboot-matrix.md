# 重启方式矩阵

[返回 README](../README.md)

本文档按当前持久化的 `Primary Boot OS`（`PABL-FB` / `Android` / `UEFI ESP`）分别列出各运行模式之间的切换与重启方式（暂不考虑 A/B 切槽场景）。表格中每一行代表当前所处模式，每一列代表目标模式。

通用前提与说明：

- 硬件组合键：原厂进入 `Bootloader` 为 `Power + Vol Up`，原厂进入 `Recovery` 为 `Power + Vol Up + Vol Down`；设备启动后保持按住 `Vol Down` 可稳定拦截并进入 `PABL-FB`。
- 涉及 `fastboot reboot fastboot` 均需要较高版本的 `platform-tools`。
- 从 `UEFI ESP` 命令行直达的用法暂未纳入本矩阵；从 `PABL-FB` 触发 `Boot to Android` / `Boot to ESP` / `Recovery mode` / `oem boot-android` / `oem boot-recovery` 均为当前生命周期直接引导，无需额外冷重启。
- 有关各扩展命令的参数与安全门控细节，请参阅 [Fastboot 扩展命令与安全门控](fastboot-commands.md) 与 [启动流程、菜单与分区状态管理](boot-and-partition-management.md)。

## Primary Boot OS = PABL-FB（`primary-boot-os: fastboot`）

| 当前 \ 目标 | Android | FastbootD | Recovery | Bootloader | PABL-FB | UEFI ESP | EDL | Power Off |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Android | 先 `adb reboot` 进 `PABL-FB`，再选 `Boot to Android` / `oem boot-android` | `adb reboot fastboot` | `adb reboot recovery` | `adb reboot bootloader` | 系统重启 / `adb reboot` | 先 `adb reboot` 进 `PABL-FB`，再选 `Boot to ESP` | `adb reboot edl`（若不可用则经 `PABL-FB`） | 系统关机 / `adb shell reboot -p` |
| FastbootD | 先 `fastboot reboot` 进 `PABL-FB`，再进 Android | `fastboot reboot fastboot` | `fastboot reboot recovery` / 菜单 `Enter recovery` | `fastboot reboot bootloader` / 菜单 `Reboot to bootloader` | `fastboot reboot` / 菜单 `Reboot system now` | 先 `fastboot reboot` 进 `PABL-FB`，再选 `Boot to ESP` | 经 `PABL-FB` | 菜单 `Power off` |
| Recovery | 先选 `Reboot system now` 进 `PABL-FB`，再进 Android | 菜单 `Enter fastboot` / `adb reboot fastboot` | `adb reboot recovery` / 重启按 `Power + Vol Up + Vol Down` | 菜单 `Reboot to bootloader` / `adb reboot bootloader` | 菜单 `Reboot system now` / `adb reboot` | 先选 `Reboot system now` 进 `PABL-FB`，再选 `Boot to ESP` | 经 `PABL-FB`（或 Recovery 内 `adb reboot edl`） | 菜单 `Power off` |
| Bootloader | 先 `START` / `fastboot reboot` 进 `PABL-FB`，再进 Android | `fastboot reboot fastboot` | `fastboot reboot recovery` / 菜单 `Recovery mode` | `fastboot reboot bootloader` / 菜单 `Restart bootloader` | 菜单 `START` / `fastboot reboot` / `fastboot continue` | 先 `START` / `fastboot reboot` 进 `PABL-FB`，再选 `Boot to ESP` | 经 `PABL-FB` | 菜单 `Power off` |
| PABL-FB | 菜单 `Boot to Android` / `fastboot oem boot-android` | `fastboot reboot fastboot`（或经 `Recovery` 选 `Enter fastboot`） | 菜单 `Recovery mode` / `fastboot oem boot-recovery` / `fastboot reboot recovery` | 菜单 `Reboot to ABL` / `fastboot reboot bootloader` | 菜单 `Reboot to Post-ABL Fastboot` / `fastboot oem reboot-post-abl` / `fastboot reboot` | 菜单 `Boot to ESP` | 菜单 `Reboot to EDL` / `fastboot oem reboot-edl` | 菜单 `Power off` |
| UEFI ESP | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 |
| EDL | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | — | QCom 9008 XML 指令 |
| Power Off | 按 `Power` 进 `PABL-FB` 后选 `Boot to Android` | 先进 `Recovery` 选 `Enter fastboot`（或经 `Bootloader`/`PABL-FB`） | `Power + Vol Up + Vol Down` | `Power + Vol Up` | 短按 `Power`（或启动后按住 `Vol Down`） | 按 `Power` 进 `PABL-FB` 后选 `Boot to ESP` | 经 `PABL-FB` 选 `Reboot to EDL` | — |

## Primary Boot OS = Android（`primary-boot-os: android`）

| 当前 \ 目标 | Android | FastbootD | Recovery | Bootloader | PABL-FB | UEFI ESP | EDL | Power Off |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Android | 系统重启 / `adb reboot` | `adb reboot fastboot` | `adb reboot recovery` | `adb reboot bootloader` | 重启后保持按住 `Vol Down` | 重启按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to ESP` | `adb reboot edl`（若不可用则经 `PABL-FB`） | 系统关机 / `adb shell reboot -p` |
| FastbootD | `fastboot reboot` / 菜单 `Reboot system now` | `fastboot reboot fastboot` | `fastboot reboot recovery` / 菜单 `Enter recovery` | `fastboot reboot bootloader` / 菜单 `Reboot to bootloader` | 重启后保持按住 `Vol Down` | 重启按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to ESP` | 经 `PABL-FB` | 菜单 `Power off` |
| Recovery | 菜单 `Reboot system now` / `adb reboot` | 菜单 `Enter fastboot` / `adb reboot fastboot` | `adb reboot recovery` / 重启按 `Power + Vol Up + Vol Down` | 菜单 `Reboot to bootloader` / `adb reboot bootloader` | 重启后保持按住 `Vol Down` | 重启按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to ESP` | 经 `PABL-FB`（或 Recovery 内 `adb reboot edl`） | 菜单 `Power off` |
| Bootloader | 菜单 `START` / `fastboot reboot` / `fastboot continue` | `fastboot reboot fastboot` | `fastboot reboot recovery` / 菜单 `Recovery mode` | `fastboot reboot bootloader` / 菜单 `Restart bootloader` | `START` / `fastboot reboot` 后保持按住 `Vol Down` | 重启按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to ESP` | 经 `PABL-FB` | 菜单 `Power off` |
| PABL-FB | 菜单 `START` / `Boot to Android` / `fastboot continue` / `fastboot reboot` / `fastboot oem boot-android` | `fastboot reboot fastboot`（或经 `Recovery` 选 `Enter fastboot`） | 菜单 `Recovery mode` / `fastboot oem boot-recovery` / `fastboot reboot recovery` | 菜单 `Reboot to ABL` / `fastboot reboot bootloader` | 菜单 `Reboot to Post-ABL Fastboot` / `fastboot oem reboot-post-abl` | 菜单 `Boot to ESP` | 菜单 `Reboot to EDL` / `fastboot oem reboot-edl` | 菜单 `Power off` |
| UEFI ESP | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 |
| EDL | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | — | QCom 9008 XML 指令 |
| Power Off | 短按 `Power` | 先进 `Recovery` 选 `Enter fastboot`（或经 `Bootloader`/`PABL-FB`） | `Power + Vol Up + Vol Down` | `Power + Vol Up` | 开机后保持按住 `Vol Down` | 开机按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to ESP` | 经 `PABL-FB` 选 `Reboot to EDL` | — |

## Primary Boot OS = UEFI ESP（`primary-boot-os: esp`）

| 当前 \ 目标 | Android | FastbootD | Recovery | Bootloader | PABL-FB | UEFI ESP | EDL | Power Off |
| --- | --- | --- | --- | --- | --- | --- | --- | --- |
| Android | 重启按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to Android` | `adb reboot fastboot` | `adb reboot recovery` | `adb reboot bootloader` | 重启后保持按住 `Vol Down` | 系统重启 / `adb reboot` | `adb reboot edl`（若不可用则经 `PABL-FB`） | 系统关机 / `adb shell reboot -p` |
| FastbootD | 重启按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to Android` | `fastboot reboot fastboot` | `fastboot reboot recovery` / 菜单 `Enter recovery` | `fastboot reboot bootloader` / 菜单 `Reboot to bootloader` | 重启后保持按住 `Vol Down` | `fastboot reboot` / 菜单 `Reboot system now` | 经 `PABL-FB` | 菜单 `Power off` |
| Recovery | 重启按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to Android` | 菜单 `Enter fastboot` / `adb reboot fastboot` | `adb reboot recovery` / 重启按 `Power + Vol Up + Vol Down` | 菜单 `Reboot to bootloader` / `adb reboot bootloader` | 重启后保持按住 `Vol Down` | 菜单 `Reboot system now` / `adb reboot` | 经 `PABL-FB`（或 Recovery 内 `adb reboot edl`） | 菜单 `Power off` |
| Bootloader | 重启按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to Android` | `fastboot reboot fastboot` | `fastboot reboot recovery` / 菜单 `Recovery mode` | `fastboot reboot bootloader` / 菜单 `Restart bootloader` | `START` / `fastboot reboot` 后保持按住 `Vol Down` | 菜单 `START` / `fastboot reboot` / `fastboot continue` | 经 `PABL-FB` | 菜单 `Power off` |
| PABL-FB | 菜单 `Boot to Android` / `fastboot oem boot-android` | `fastboot reboot fastboot`（或经 `Recovery` 选 `Enter fastboot`） | 菜单 `Recovery mode` / `fastboot oem boot-recovery` / `fastboot reboot recovery` | 菜单 `Reboot to ABL` / `fastboot reboot bootloader` | 菜单 `Reboot to Post-ABL Fastboot` / `fastboot oem reboot-post-abl` | 菜单 `START` / `Boot to ESP` / `fastboot continue` / `fastboot reboot` | 菜单 `Reboot to EDL` / `fastboot oem reboot-edl` | 菜单 `Power off` |
| UEFI ESP | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 | 受运行软件控制 |
| EDL | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | QCom 9008 XML 指令 | — | QCom 9008 XML 指令 |
| Power Off | 开机按住 `Vol Down` 进 `PABL-FB`，再选 `Boot to Android` | 先进 `Recovery` 选 `Enter fastboot`（或经 `Bootloader`/`PABL-FB`） | `Power + Vol Up + Vol Down` | `Power + Vol Up` | 开机后保持按住 `Vol Down` | 短按 `Power` | 经 `PABL-FB` 选 `Reboot to EDL` | — |
