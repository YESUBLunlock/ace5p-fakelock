# Android 层 OTA 兼容与自动迁移方案（KernelSU MetaMount Bridge）

[返回 README](../README.md)

本文档说明如何在保留 NO_AVB 分区布局、PABL-FB 引导程序及可用 `abl` / `xbl` 启动链部件的前提下，使联想官方增量与全量 A/B OTA 在 Android 15/17（ZUXOS）上正常完成块级 diff 与写入，并在切槽生效前自动完成 PABL-FB 无损迁移与启动链回填。由于 PABL-FB 已将 KeyMint OEM RoT 与 FRS 上下文与原厂 `AVB2` 完全对齐，即便某次 OTA 意外覆盖或清除了 PABL-FB，在同系统版本/补丁级别的目标槽位还原原厂引导镜像与 GPT4 后仍可正常解密 `/data` 而不丢失用户数据；本桥接模块主要承担 OTA 流程留存与免手动回刷的增强职责，而非数据存亡的单一风险点。

## 背景与统一三洞分区表

早期方案为进入 `NO_AVB` 需要按当前活动槽位切换两套 LUN4 分区表（分别保留非活动槽的 `pvmfw`）。实测表明，原厂 ABL 仅检查当前活动槽位的 `pvmfw_<active>`；当在 LUN4 GPT（参见 `partition_table/Slot_B_GPT_main4 - 副本.bin`）中同时移除 `vbmeta_a`（`idx 14`，LBA `137946..137961`）、`pvmfw_a`（`idx 29`，LBA `217754..218009`）与 `pvmfw_b`（`idx 62`，LBA `428308..428563`）且保持 `bak_lba=1048575`、`last_lba=1048570` 时，A/B 双槽均可直接稳定启动，且具备以下优势：

- OTA 全程无需改写磁盘上的 LUN4 GPT 分区表，消除改表掉电变砖风险。
- 当新槽启动失败时，XBL / ABL 可直接按原生 A/B 重试机制自动回滚至旧槽，不会因旧槽残留 `pvmfw` 导致回滚死锁。

## 系统侧架构与零竞态“阻止重启”机制

本方案以 KernelSU（搭配 `hybrid_mount` 等 MetaMount 元模块）为前提，源码位于仓库 `android_ota/` 目录，由三个原生 AArch64 组件组成：

- `pabl_otad`（根权限后台守护进程与 CLI 工具，监听 `/dev/pabl_ota/otad.sock`）
- `pabl_ue_shim`（通过 MetaMount 替换 `/system/bin/update_engine` 的轻量入口包装器）
- `libpabl_ue_hook.so`（通过 `LD_PRELOAD` 注入原厂 `/dev/pabl_ota/update_engine.real` 的 `IBootControl::setActiveBootSlot` 拦截钩子）

### 1. 隔离挂载命名空间与非破坏性影子块设备

1. 在 `post-fs-data.sh` 阶段（早于 MetaMount 挂载），脚本将系统原版 `/system/bin/update_engine` bind-mount 至 `/dev/pabl_ota/update_engine.real`，并将 `pabl_otad` 复制到 `tmpfs` 目录 `/dev/pabl_ota/pabl_otad` 启动，守护进程启动即切换到 `/` 工作目录且不保留常驻 `/data` 文件描述符。
2. `pabl_otad` 启动后准备两类基于 `/dev/loop-control`（4096 字节块大小、匹配原厂 SELinux 标签）的本地影子设备：
   - 3 个 GPT 洞可读写 loop 设备（`vbmeta_a`、`pvmfw_a`、`pvmfw_b`）：从 `/dev/block/sde` 对应物理 LBA 预读内容做初始种子，并记录初始 SHA-256。
   - 当前活动槽只读影子 loop 设备：`boot_<active>` 首次启动由物理分区内的无损 `TrailingBoot` 字节级重建至 `/data/adb/pabl_ota/work/src_boot.img` 并保存元数据缓存 `/data/adb/pabl_ota/work/src_boot.meta`（包含活动槽位、`pabl_read_phys_boot_meta_fast()` 计算的物理头/尾紧凑指纹、payload CRC32 与缓存文件 inode/mtime），后续开机只要物理 `boot_<active>` 与缓存文件未变化即直接复用 `src_boot.img`，避免重复读写 96 MiB 分区与全盘哈希（旧版有损镜像可回退使用 `stock/slot_<active>/boot.img`）；`abl_<active>`、`xbl_<active>`（通过配置 `pinned_partitions=abl,xbl` 控制）来自 `/data/adb/pabl_ota/stock/slot_<active>/` 归档的原厂基线；当 `/data/adb/pabl_ota/stock/slot_<active>/init_boot.img` 已归档时，亦同步挂出 `init_boot_<active>` 只读影子，避免已修补 KernelSU LKM 的活动槽影响下一次增量 OTA diff。
3. 零冲突关机卸载：`pabl_otad` 内部通过独立线程调用 Bionic `__system_property_wait()` 持续监听 `sys.powerctl`、`sys.shutdown.requested` 与 `init.svc.vold`（由 `running` 离开至 `stopping`/`stopped`），在系统重启或关机初期（先于 `sysrq: Terminate All Tasks` 与 `init` 首次尝试卸载 `/data`）立即置位退出状态、关闭监听套接字并按 `g_mig_lock` 同步卸载全部已挂载影子 loop 设备后退出。
4. 当 `init` 拉起 `update_engine` 时，`pabl_ue_shim` 首先执行 `unshare(CLONE_NEWNS)` 与 `MS_SLAVE` 隔离，通知 `pabl_otad` 通过 `setns()` 仅在该私有命名空间内用 `tmpfs` 接管 `/dev/block/by-name` 与 `/dev/block/platform/soc/1d84000.ufshc/by-name`，将上述洞分区与活动槽源分区指向对应影子 loop，其余所有目标分区（含 `super`、`boot_<target>`、`abl_<target>`、`xbl_<target>` 等）全部直通真实物理分区。
5. 整个下载、校验与写入期间，磁盘上当前活动槽的 `boot`、`abl`、`xbl` 与 LUN4 GPT 保持一字节未动；OTA 中途任意时刻断电或取消，设备均可无损回到当前系统。

### 2. Fail-Closed 切槽拦截与自动迁移流水线

`update_engine` 完成全部目标分区写入与 SHA-256 校验后，在发布“已更新，需要重启”状态前会调用 AIDL 接口 `BpBootControl::setActiveBootSlot(target_slot)`。`libpabl_ue_hook.so` 同步拦截该调用并向 `pabl_otad` 发起 `MIGRATE <target_slot>`：

1. 预检 `/data/adb/pabl_ota/pinned/` 下全部固定启动链镜像（`abl.img`、`xbl.img`）的完整性、`.sha256` 校验与目标分区尺寸匹配性；启用 `ksud_patch_ota=1` 时同步预检 `ksud` 路径与 KMI 版本。
2. 检查 3 个 GPT 洞的实时内容；若内容被本次 OTA 修改，则写回 `/dev/block/sde` 对应 LBA 并回读校验 SHA-256。
3. 从新写入的目标分区原子备份纯净原厂 `abl_<target>`、`xbl_<target>` 到 `/data/adb/pabl_ota/stock/slot_<target>/`（连同 `.sha256`），供下一次增量 OTA diff 使用。
4. 将新槽原厂 `boot_<target>` 暂存后校验其 1032 字节 OEM AVB 公钥与当前活动槽一致（防止不同签名密钥导致 `/data` FBE 解密失败），连同当前活动槽（或 `pinned/pabl_fb.img`）的 PABL-FB 前端封装为无损 `TrailingBoot` 格式写回 `boot_<target>`，并完成 CRC32 与重建 SHA-256 双重回读验证。
5. 动态解析 `readlink -f /dev/block/by-name/abl_<target>` 与 `xbl_<target>`（自动清理并恢复 `force_ro` 与 `BLKROSET` 只读标志），回填 `/data/adb/pabl_ota/pinned/` 中经验证可用的 NO_AVB `abl.img` 与 `xbl.img`，写后回读校验 SHA-256。
6. 将目标槽位原厂 `init_boot_<target>` 备份至 `/data/adb/pabl_ota/stock/slot_<target>/init_boot.img`，清除 `init_boot_<target>` 的 `BLKROSET` 只读标志，并在可写工作目录执行 `ksud boot-patch --ota --kmi <kmi> --flash`（失败则直接 fail-closed 中止切槽并恢复只读保护）。
7. 仅当以上步骤全部成功时，钩子才放行真正的 `setActiveBootSlot(target_slot)`；在迁移结束或失败时，系统更新界面停留在完成阶段或直接报错中止切槽，不暴露重启入口且活动槽保持为旧槽。

> [!CAUTION]
> **切勿在未准备完整原厂基线与可用 NO_AVB `abl`/`xbl` 镜像的情况下强制修改槽位或跳过迁移校验；在未还原全套原厂签名镜像与原厂 GPT 前也严禁回锁 Bootloader，否则新旧槽均可能失去 NO_AVB 引导能力并触发无法启动。**

## `init_boot` 与 KernelSU 强绑定自动修补流程

由于 PABL-FB 占据 `boot` 分区前端并改写了原厂镜像头部结构，KernelSU App 的图形界面无法从 `boot` 自动识别 KMI，因此无法直接靠图形向导完成“安装到另一个槽位”。模块默认启用强制绑定步骤 `ksud_patch_ota=1`：

1. 自动识别目标 KMI（配置项 `ksud_kmi=auto` 时优先调用 `ksud boot-info current-kmi`，回退解析 `uname -r`，如 `android15-6.6`；也可在 `config.conf` 中手动指定）。
2. 在迁移末尾（切槽前）先将新写入的纯净原厂 `init_boot_<target>` 归档至 `/data/adb/pabl_ota/stock/slot_<target>/init_boot.img`（供后续增量 OTA 挂出只读影子参与块级 diff），再清除 `BLKROSET` 只读锁并切换到可写工作目录执行 `ksud boot-patch --ota --kmi <kmi> --flash`，并将完整日志记录到 `/data/adb/pabl_ota/logs/ksud_patch.log`。
3. 该步骤同样遵循 fail-closed：若 `ksud` 缺失、KMI 无法判定或修补刷写任一环节失败，迁移会立即中止并拦截切槽。迁移全部成功后即可直接点击系统更新重启，无需再手动进 KernelSU App 选槽修补。

若某次升级暂不希望自动注入 KernelSU，可在 `/data/adb/pabl_ota/config.conf` 中将 `ksud_patch_ota=0`。

## 构建模块与 Day-0 基线导入

### 1. 在 WSL2 中编译打包模块

需准备 Android NDK r29（默认路径 `/home/user/ndk/android-ndk-r29`），在仓库执行：

```bash
bash android_ota/build_module.sh
```

构建产物输出至 `android_ota/output/pabl_ota_bridge.zip`，可通过 KernelSU 管理器直接刷入并重启生效。

### 2. Day-0 部署顺序与基线管理

按真实装机顺序，用户通常已经刷入 PABL-FB 与可用 NO_AVB `abl`/`xbl` 并开机进入 Android，随后安装 `pabl_ota_bridge.zip`：

1. 安装模块时，`customize.sh` 会自动执行 `pabl_otad capture-pinned`（守护进程启动时亦会兜底执行），直接从当前已成功启动的活动槽位抓取可工作的 NO_AVB `abl`/`xbl` 存入 `/data/adb/pabl_ota/pinned/`（带 `.sha256` 与 `pinned.meta`）。此步骤不会触碰 `stock/` 目录，因此绝不会污染基线。
2. 此时全量 OTA 已立即就绪；针对增量 OTA，请根据手头是否保留当前系统版本的纯净原厂镜像选择对应路径：

路径 A：手头保留当前系统版本未修改的原厂 `abl`/`xbl`（可立即支持增量 OTA）

通过 `init-baseline` 导入纯净原厂基线（`--slot` 省略时自动识别当前活动槽；`pinned/` 已有时无需重复传入 `--pinned-*`；若当前槽位仍为旧版 `LEGACY_V1` 尾随容器，可先刷入新版 PABL-FB 并重刷一次 `kernel_boot`，或附带 `--stock-boot`）：

```sh
/data/adb/modules/pabl_ota_bridge/bin/pabl_otad init-baseline \
  --stock-abl /data/local/tmp/stock_abl_b.img \
  --stock-xbl /data/local/tmp/stock_xbl_b.img \
  --stock-boot /data/local/tmp/stock_boot_b.img
```

路径 B：当前版本已预先替换 `abl`/`xbl` 且未留存当前版本的纯净原厂备份（先全量自愈）

无需执行 `init-baseline`，切勿将已替换的现役 `/dev/block/by-name/abl_<active>` 或 `xbl_<active>` 导入 `stock/`（`pabl_otad` 内置脏基线拦截会主动拒绝任何与 `pinned/` 或现役已替换分区哈希一致的输入以及 `/dev/block/` 设备路径；仅当确认旧版系统原厂 `abl`/`xbl` 原生支持 NO_AVB 时才可显式附加 `--stock-is-native-noavb`）。直接执行一次全量 OTA，`pabl_otad` 会在迁移期间自动归档新槽纯净原厂 `abl`/`xbl` 并写入 `baseline.meta`（`state=CLEAN`）及无损 `LOSSLESS_V2` 尾随 `boot`，自此后续全部增量 OTA 即可全自动正常进行。

可通过以下命令随时检查基线纯净状态、当前活动槽 `boot` 容器状态以及全量/增量 OTA 就绪度：

```sh
/data/adb/modules/pabl_ota_bridge/bin/pabl_otad status
/data/adb/modules/pabl_ota_bridge/bin/pabl_otad verify-boot /dev/block/by-name/boot_b
```

常用运行日志、状态反馈与 CLI 管理：

- 动态模块描述：`pabl_otad` 会在安装、启动、基线变更以及 OTA 迁移成功/失败时自动原子更新 `/data/adb/modules/pabl_ota_bridge/module.prop` 的 `description=` 行，在 KernelSU 管理器模块列表直接展示实时状态（如 `[Status: Baseline ✅ | Pinned ✅]`、`[Status: Baseline ❌ | Pinned ✅, apply full OTA or init-baseline first]` 或 `[Status: ERROR ❌, boot signature mismatch!]`）。
- 手动刷新与错误清理：可执行 `pabl_otad update-prop` 立即重新计算描述状态；若需清除持久化错误提示（`/data/adb/pabl_ota/last_error.txt`），可执行 `pabl_otad clear-error`。
- 启动与守护进程日志：`/data/adb/pabl_ota/logs/otad.log`、`/data/adb/pabl_ota/logs/service.log`、`/data/adb/pabl_ota/logs/ksud_patch.log`
- 最近一次迁移与错误摘要：`/data/adb/pabl_ota/last_migration.txt`、`/data/adb/pabl_ota/last_error.txt`
- 策略配置文件：`/data/adb/pabl_ota/config.conf`（支持调整 `pinned_partitions`、`check_oem_pubkey`、`use_pinned_pabl_fb`、`ksud_patch_ota`、`ksud_kmi`、`update_manifest_url`）

## 模块自更新、极简 WebUI 与 `misc+0x2000` 更新联动

模块通过 `module.prop` 中的 `updateJson` 对接 KernelSU 原生更新检查，并内置极简单页 WebUI（`webroot/index.html`，无 `action.sh`），通过 `ksu.exec()` 调用 `pabl_otad` 管理模块与 PABL-FB 的版本检测及状态同步：

- 统一清单 `update.json`：仓库根目录 `update.json` 同时包含 KernelSU 标准字段（`version`、`versionCode`、`zipUrl`、`changelog`）与扩展对象 `pabl_fb`（`version`、`versionCode`、`imgUrl`、`sha256`、`changelog`）。模块与 PABL-FB 的整数版本号（`versionCode`）均由 `git rev-list --count HEAD` 生成，版本名读取根目录 `VERSION`（格式 `vx.y.z[-rc1|-rc2|-dev|-beta]`）。
- WebUI 功能（KernelSU 管理器内打开）：
  - 读取并展示当前模块版本、正在运行的 PABL-FB 版本（来自 `ro.boot.pabl_fb.ver_code` / `ro.boot.pabl_fb.ver_name`，或 `/proc/bootconfig` / `/proc/cmdline`）以及 `misc` 分区偏移 `0x2000` 处保存的更新提示状态。
  - 支持在界面编辑并保存 `update_manifest_url`（默认指向仓库 `main` 分支 `update.json`），通过 WebView `fetch()` 拉取远端清单比对模块与 PABL-FB 更新，并将结果写入 `misc+0x2000`（`PABL_UPDATE_HINT`）。
  - 支持在系统内直接就地刷入 PABL-FB 前段（自动探测并刷入所有包含有效 PABL-FB 魔数的 `boot_a`/`boot_b` 槽位，先写非活动槽再写活动槽，严格保留 `0x7FF000` `PABT` 元数据与尾随 Android 内核，并在完成后自动更新 `/data/adb/pabl_ota/pinned/pabl_fb.img` 及 `.sha256`）：
    - 在线下载更新（`update.json`）：强制要求 `pabl_fb.sha256` 为有效 64 位 SHA-256 十六进制串，下载并校验哈希通过后分段写入暂存区刷入。
    - 本地文件或路径刷入：支持网页文件选择器上传或直接指定设备本地路径，对输入镜像执行 BootImg v3/v4 头、`PurePayloadEnd <= 0x7FF000`、零填充尾部、BootShim `ARMd`（`+0x38`）、UEFI `_FVH`（`+0x98`）及完整 gzip 流校验后刷入。
  - 支持手动写入测试版本号、忽略当前远端版本（`dismissed_ver_code`）或清除 `misc+0x2000` 提示，以及刷新 `pabl_otad status`。
- 新增 `pabl_otad` 更新联动与刷入子命令：
  - `pabl_otad update-hint-get [--json] [--misc-file <path>]`：读取当前运行版本、模块版本、双槽 PABL-FB 状态、`pinned/pabl_fb.img` 哈希与 `misc+0x2000` 提示状态。
  - `pabl_otad update-hint-set --pabl-code <u32> --pabl-name <str> [--mod-code <u32>] [--mod-name <str>] [--module-upd <0|1>] [--enabled <0|1>] [--reset-dismiss] [--misc-file <path>]`：在 `misc+0x2000` 写入带 IEEE CRC32 校验的更新提示并回读验证，不触碰 `0x0000` BCB、`0x1000` 启动配置及 `0x8000` Virtual A/B 区域。
  - `pabl_otad update-hint-dismiss [--pabl-code <u32>] [--misc-file <path>]`：记录已忽略版本号，抑制 PABL-FB 重复提示直到出现更高版本。
  - `pabl_otad update-hint-clear [--misc-file <path>]`：清零 `misc+0x2000` 更新提示结构体并回读验证。
  - `pabl_otad config-set-url <url>`：校验并原子更新 `config.conf` 中的 `update_manifest_url`。
  - `pabl_otad stage-b64 <--begin b64|--append b64|--commit|--abort>`：供 WebUI 将浏览器下载或选取的 PABL-FB 镜像分片暂存至 `/data/adb/pabl_ota/work/pabl_stage.img`。
  - `pabl_otad flash-pabl <img_path> [--sha256 <64hex>] [--slot auto|a|b|ab]`：校验并就地更新存在 PABL-FB 的槽位前段（刷前备份旧前段、写后全量回读 SHA-256 校验、校验 `PABT` 完整性，异常自动回滚），完成后自动更新 `/data/adb/pabl_ota/pinned/pabl_fb.img` 并清理过期 `src_boot.meta`。
  - `pabl_otad sync-rtc-anchor [--force] [--misc-file <path>]`：读取当前硬件 RTC 原始计数（`/sys/class/rtc/rtc0/since_epoch` 或 `/dev/rtc0`）、系统 UTC 时间与本地时区偏移，将其写入 `misc+0x2100`（`PABL_RTC_ANCHOR`，与 `+0x2000` 更新提示互不干扰）。该操作会在 `service.sh` 检测到 `sys.boot_completed=1` 以及 `pabl_otad` 收到关机/重启触发退出前自动执行；当未传 `--force` 且已有有效锚点的推算偏差不超过 60 秒且时区未变时自动跳过写入，以减少对 `misc` 闪存的无效擦写。
