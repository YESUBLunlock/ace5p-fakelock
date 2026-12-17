# 构建、校验、目录结构与刷入指南

[返回 README](../README.md)

本文档提供仓库目录说明、WSL2 Ubuntu 22.04 编译与自动化校验步骤，以及将构建产物刷入设备的具体方式。

## 1. 目录结构

```text
.
├── .github/workflows/
│   └── build.yml         # GitHub Actions Ubuntu 24.04 + LLVM-14 自动构建与 Draft Release 工作流
├── docs/                 # 分类技术文档
├── src_overlay/          # 覆盖至 mu_aloha_platforms 的平台配置、源码修改、补丁与 TB522 DXE
│   ├── Platforms/
│   │   ├── AndromedaPkg/ # FB 3x 字体、SimpleFbDxe D-Cache flush、BDS 直通 LinuxLoader
│   │   ├── PakalaPkg/    # lenovo-tb522 12GB 内存表、3840x2560 GOP、SecProtocolFinderLib 等
│   │   └── QcomModulePkg/# LinuxLoader / Fastboot UI / Boot to ESP / Toggle Primary Boot OS
│   ├── Silicon/QC/Sm8750/
│   ├── build_cfg/
│   └── patches/          # 自动导出的 QcomModulePkg git diff 补丁
├── scripts/
│   ├── setup_wsl_env.sh          # 初始化并校验锁定上游提交、NuGet 与 Python 3.11 依赖
│   ├── requirements.lock.txt     # 锁定的 Python 3.11 依赖版本清单
│   ├── build_pakala.sh           # 一键同步 src_overlay、编译预初始化程序、BootShim、V4 镜像、Android 模块与 update.json
│   ├── generate_update_json.py   # 读取 VERSION、提交计数与镜像 SHA-256 生成 update.json
│   ├── no_avb_preinit.c          # 独立 AArch64 预初始化助手（用于 NO_AVB 场景二阶段 fstab 绑定）
│   ├── verify_rebuilt_images.py  # 自动化校验 BootShim、MemoryMap、BDS、全部 DXE 二进制补丁
│   ├── verify_oem_rot.py         # 在线/离线校验 OEM RoT、FRS devinfo 状态与 KMKD 密钥链
│   ├── extract_logfs.py          # 从导出的 logfs 镜像提取启动与内核崩溃日志
│   ├── unpack_and_extract.py     # 参考/固件解包与 DXE 提取工具
│   └── sahara_900e_dump.py       # 900E Sahara 内存转储脚本
└── README.md
```

## 2. 构建与校验（WSL2 Ubuntu 22.04）

完整 EDK2 源码树与编译中间产物保留在 WSL2 ext4 工作区，构建脚本会自动同步 `src_overlay/` 并将最终产物回写至 `output/`（包含 `output/uefi_tb522_nosb_v4.img`、`output/SM8750_EFI_TB522_NOSB.fd`，以及在检测到 Android NDK 时自动打包的 `output/pabl_ota_bridge.zip` 与带实时 SHA-256 的 `output/update.json`；可通过 `BUILD_MODULE=0` 或 `GENERATE_UPDATE_JSON=0` 关闭对应步骤）：

```bash
# 1. 首次初始化 WSL2 构建环境（克隆 mu_aloha_platforms、安装 Python 3.11 依赖与 nuget）
bash scripts/setup_wsl_env.sh

# 2. 全量干净构建 BootShim 与 V4 引导镜像（输出到 output/uefi_tb522_nosb_v4.img）
bash scripts/build_pakala.sh

# 日常增量开发编译可使用：
CLEAN_BUILD=0 bash scripts/build_pakala.sh

# 3. 校验生成的 V4 镜像与全部补丁（需确认输出 ALL VERIFICATION CHECKS PASSED.）
python3 scripts/verify_rebuilt_images.py
```

在 Windows 侧亦可直接调用 WSL2 触发构建与校验：

```powershell
wsl -d Ubuntu-22.04 -e env CLEAN_BUILD=1 bash /mnt/f/AgentTempWorkzone/self_compiled_edkii_bootloader/scripts/build_pakala.sh
python scripts/verify_rebuilt_images.py
```

## 3. 刷入与测试

> [!IMPORTANT]
> 操作前必须先备份原厂 `boot` 分区。如有可能，进行全分区备份。
>
> 本设备原厂 Bootloader 不支持 `fastboot boot` 临时引导命令，且在常规 Fastboot 模式下屏蔽了 `fastboot flash` 写入。因此必须通过 `fastbootd` 或 EDL 刷入 `output/uefi_tb522_nosb_v4.img`。
>
> 若已启用尾随内核共存布局并希望在不覆盖内核的情况下更新 Post-ABL Fastboot，请使用 `fastboot flash pabl_fb`；在 PABL-FB 内 `fastboot flash boot` 与 `fastboot erase boot` 会自动保护前段固件并重定向至尾随内核区，如需整分区覆盖或恢复完整原厂镜像，请使用 `fastboot flash raw_boot`。
>
> 在相同系统版本与安全补丁级别的槽位上，原厂 Android 与当前版 PABL-FB 之间的双向切换与回退均已支持保留 `/data` 用户数据（还原原厂 LUN4 GPT 时请确认活动槽位与目标系统一致；改动引导分区前仍建议提前备份个人数据）。

> [!CAUTION]
> **在 EDL（9008）模式下操作时，务必确认只写入当前活动槽位的 `boot_a` 或 `boot_b` 分区；误刷或误擦除 XBL、ABL、GPT 等关键引导分区，或在未备份的情况下破坏设备唯一出厂分区，可能导致设备永久变砖或不可逆损坏。**

### 方式一：通过 fastbootd 刷入

```powershell
adb reboot fastboot
fastboot flash boot output/uefi_tb522_nosb_v4.img
```

### 方式二：通过 EDL（9008）刷入

进入高通 9008 下载模式后，使用联想官方支持的 EDL 刷机工具将 `output/uefi_tb522_nosb_v4.img` 写入当前活动槽位的 `boot_a` 或 `boot_b` 分区即可。

### 方式三：在本 Fastboot 内直接更新

若设备当前已经运行本项目的 Post-ABL Fastboot 界面，且槽位尾随区已刷入 Android/Linux 内核（`kernel_boot`），请使用 `pabl_fb` 仅就地更新前段固件并保留尾随内核：

```powershell
fastboot flash pabl_fb output/uefi_tb522_nosb_v4.img
```

如需覆盖整个 `boot` 分区（例如彻底还原原厂完整 `boot.img` 或覆盖未安装 PABL-FB 的槽位）：

```powershell
fastboot flash raw_boot <stock_boot.img>
```

## 4. GitHub Actions 自动构建与 Draft Release

仓库在 `.github/workflows/build.yml` 提供了基于 `ubuntu-24.04` 的自动构建工作流：

- 工具链与版本锁定：显式安装 Ubuntu 24.04 官方源中的 LLVM-14（`clang-14`、`lld-14`、`llvm-14`）与 Python 3.11，并通过 `setup_wsl_env.sh` 与 `build_pakala.sh` 锁定 `mu_aloha_platforms` 提交、`clo_abl_edk2` 标签与提交、NuGet CLI 版本及 SHA-256，以及 `scripts/requirements.lock.txt` 中的全部 Python 依赖。
- 触发与校验：仅通过 `workflow_dispatch` 手动触发，执行全量干净构建与 `scripts/verify_rebuilt_images.py` 校验，并支持指定是否生成 Draft Release 及自定义 Tag 名称。
- 自动 Tag 与 Draft Release：开启发布选项时，并行的 `build` 与 `build-module` 任务全部校验通过后自动创建带注释 Git Tag（默认格式 `vYYYY.MM.DD-<short_sha>`），由 `scripts/generate_update_json.py` 生成带真实 SHA-256 的 `update.json`，并发布包含 `PABL-FB_TB522_yyyyMMdd.img`、`pabl_ota_bridge.zip`、`update.json`、`SM8750_EFI_TB522_NOSB.fd`、`tb522_sm8750_mojito.dtb`、`verification_report.json` 与 `SHA256SUMS.txt` 的 Draft Release（需确保仓库 Settings -> Actions -> General 中允许工作流创建 Tag 与 Release）。
