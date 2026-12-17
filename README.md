# Post-ABL Fastboot (PABL-FB) for OnePlus Ace 5 Pro (`hummer` / `24811`)

面向一加 Ace 5 Pro（`hummer` / `24811` / `CPH2649` / Snapdragon 8 Elite `SM8750`）移植的 Project Mu / EDK2 Post-ABL 引导与图形化 Fastboot 实验仓库，基于 `WASDDestroy/tb522fu-edk2-bootloader` 与真机 `uefi_a` / `xbl_config_a` / DT 内存布局适配。

> [!CAUTION]
> 本项目为首次实机移植的早期实验版本（Alpha）：
> 1. **在确认 `fastboot boot PABL-FB_HUMMER_<日期>.img` 可正常点亮屏幕、识别按键与 USB Fastboot 并能引导 Android 之前，绝对不要删除 `vbmeta` / `pvmfw`，也绝对不要回锁 Bootloader！**
> 2. 温控策略在 Fastboot / UEFI 阶段尚未接管，请勿长时间停留充电或置于高温环境。

## 目标设备规格

- 机型与代号：OnePlus Ace 5 Pro（`hummer` / `prjname=24811` / `CPH2649`）
- SoC 平台：Qualcomm Snapdragon 8 Elite / SM8750（`Pakala`）
- 内存配置：12 GB LPDDR5X (`0x300000000`) + UFS
- 屏幕分辨率：`1264x2780`（`Panel_AA590_P_3_A0020_dsc_cmd`）
- 内存映射关键避让：
  - `DXE Heap Low` 位于 `0xBE360000..0xC2000000`，避开一加 `gunyah_hyp_region1@0xBD930000..0xBE130000`
  - `DXE Heap` 结束于 `0xD4E00000`，避开 `hwfence-shmem@0xD4E23000..0xD5100000`
- 内置 OEM AVB Root of Trust 公钥：一加原厂 `vbmeta_a` 1032 字节公钥（SHA-256 `1799b97e6a3d4daa0e76710d7492aaccc97ea12d9673fc58e72ce7d3ab16d8c6`）

## GitHub Actions 云端编译步骤（推荐）

本仓库已在本地提取了真机 DXE 驱动并打好全部 12 处一加 `hummer` 适配补丁，只需推送到 GitHub（或直接上传压缩包到个人私有/公开仓库）即可在 Ubuntu 24.04 + LLVM 14 环境下零配置编译：

1. 将解压后的仓库目录推送到你的 GitHub 仓库（确保**保留 `.git` 目录且使用完整历史 / 非 shallow 推送**）：
   ```bash
   git remote add origin https://github.com/<你的用户名>/<仓库名>.git
   git push -u origin main
   ```
2. 打开 GitHub 仓库页面的 **Actions** -> **Build OnePlus Ace 5 Pro (hummer) UEFI (V4)** -> **Run workflow**（`create_draft_release` 默认关闭，仅编译并上传制品）。
3. 编译与静态校验通过后，在本次 Workflow 运行详情底部的 **Artifacts** 下载：
   - `hummer-uefi-v4-<commit_sha>`：内含 `PABL-FB_HUMMER_<日期>.img`、`SM8750_EFI_HUMMER_NOSB.fd`、`verification_report.json`、`SHA256SUMS.txt`
   - `hummer-ota-module-<commit_sha>`：KernelSU OTA Bridge 模块压缩包

## 必做的原厂分区备份

在执行任何引导测试或分区修改前，请先在已 Root 或 Recovery/EDL 环境下完整备份以下关键分区（A/B 双槽位）：

- `boot_a`、`boot_b`
- `init_boot_a`、`init_boot_b`
- `vendor_boot_a`、`vendor_boot_b`
- `vbmeta_a`、`vbmeta_b`
- `vbmeta_system_a`、`vbmeta_system_b`
- `pvmfw_a`、`pvmfw_b`
- `uefi_a`、`uefi_b`

## 安全首测流程（Bootloader 已解锁状态下 `fastboot boot`）

1. 校验下载的 `SHA256SUMS.txt` 与 `PABL-FB_HUMMER_<日期>.img` 哈希一致。
2. 手机重启进入原厂 Bootloader Fastboot 模式：
   ```bash
   adb reboot bootloader
   ```
3. **仅临时内存启动（不写入任何分区）**：
   ```bash
   fastboot boot PABL-FB_HUMMER_<日期>.img
   ```
4. 观察验证以下项目：
   - 屏幕是否正常以 `1264x2780` 点亮并显示 Post-ABL Fastboot 菜单；
   - 音量上/下键切换菜单项、电源键确认是否正常响应；
   - 电脑端 `fastboot devices` 及 `fastboot getvar all` 是否正常返回设备信息；
   - 选择 **Boot to Android** 或执行 `fastboot oem boot-android` 是否能正常拉起系统。
5. 若遇到任何黑屏、卡死或重启问题，长按电源键强制重启即可自动回到原厂系统，因为 `fastboot boot` 不会修改存储分区。
6. 如需本地手动编译（Ubuntu 24.04）：
   ```bash
   bash scripts/setup_wsl_env.sh
   bash scripts/build_pakala.sh
   python3 scripts/verify_rebuilt_images.py
   ```
