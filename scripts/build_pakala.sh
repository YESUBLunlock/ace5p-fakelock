#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_WIN="$(cd "${SCRIPT_DIR}/.." && pwd)"
WORK_DIR="${WORK_DIR:-$HOME/edkii_hummer_work}"
MU_DIR="${WORK_DIR}/mu_aloha_platforms"
OUT_DIR="${REPO_WIN}/output"
LOG_DIR="${REPO_WIN}/scripts"
CLEAN_BUILD="${CLEAN_BUILD:-1}"
MU_ALOHA_COMMIT="${MU_ALOHA_COMMIT:-14ef986c8dd29dd82ef3067a1ebaa9cdd02450c1}"
CLO_ABL_REPO="${CLO_ABL_REPO:-https://github.com/1vivy/edk2-gbl-chainload.git}"
CLO_ABL_FALLBACK_REPO="${CLO_ABL_FALLBACK_REPO:-https://github.com/Osilvfe/edk2-gbl-chainload.git}"
CLO_ABL_UPSTREAM_REPO="${CLO_ABL_UPSTREAM_REPO:-https://git.codelinaro.org/clo/la/abl/tianocore/edk2.git}"
CLO_ABL_TAG="${CLO_ABL_TAG:-KERNEL.PLATFORM.4.0.r1-15000-kernel.0}"
CLO_ABL_COMMIT="${CLO_ABL_COMMIT:-c63d5920b04d93c182adeb764d8befa796406ae6}"
CLO_DIR="${WORK_DIR}/clo_abl_edk2"

mkdir -p "${WORK_DIR}/.nuget/packages" "${OUT_DIR}"
export TMPDIR="${TMPDIR:-/tmp}"
export NUGET_PACKAGES="${WORK_DIR}/.nuget/packages"
export CLANG_BIN="${CLANG_BIN:-/usr/lib/llvm-14/bin/}"
export CLANGPDB_BIN="${CLANGPDB_BIN:-${CLANG_BIN}}"
export PATH="${CLANG_BIN%/}:${WORK_DIR}/bin:${PATH}"

for tool in clang lld-link llvm-objcopy; do
    if [ ! -x "${CLANG_BIN%/}/${tool}" ]; then
        echo "ERROR: Required LLVM tool missing or not executable: ${CLANG_BIN%/}/${tool}" >&2
        exit 1
    fi
done
echo "Using LLVM toolchain: $("${CLANG_BIN%/}/clang" --version | head -n 1)"

# Ensure venv is active
# shellcheck disable=SC1091
source "${WORK_DIR}/venv/bin/activate"

retry_cmd() {
    local attempt=1
    local max_attempts=3
    while true; do
        if "$@"; then
            return 0
        fi
        if [ "${attempt}" -ge "${max_attempts}" ]; then
            echo "ERROR: command failed after ${max_attempts} attempts: $*" >&2
            return 1
        fi
        echo "WARN: attempt ${attempt}/${max_attempts} failed; retrying in 10s..." >&2
        attempt=$((attempt + 1))
        sleep 10
    done
}

ACTUAL_MU_COMMIT="$(git -C "${MU_DIR}" rev-parse HEAD)"
if [ "${ACTUAL_MU_COMMIT}" != "${MU_ALOHA_COMMIT}" ]; then
    echo "ERROR: ${MU_DIR} HEAD (${ACTUAL_MU_COMMIT}) != pinned (${MU_ALOHA_COMMIT})" >&2
    exit 1
fi

fetch_clo_abl_commit() {
    local dst="$1"
    local url
    for url in "${CLO_ABL_REPO}" "${CLO_ABL_FALLBACK_REPO}" "${CLO_ABL_UPSTREAM_REPO}"; do
        [ -n "${url}" ] || continue
        echo "[0/6] Fetching CLO ABL baseline (${CLO_ABL_COMMIT}) from ${url}..."
        rm -rf "${dst}"
        mkdir -p "${dst}"
        git -C "${dst}" init -q
        if GIT_TERMINAL_PROMPT=0 GIT_HTTP_LOW_SPEED_LIMIT=1000 GIT_HTTP_LOW_SPEED_TIME=30 \
             git -C "${dst}" fetch --depth 1 "${url}" "${CLO_ABL_COMMIT}"; then
            git -C "${dst}" checkout --detach FETCH_HEAD
            return 0
        fi
        rm -rf "${dst}"
        if GIT_TERMINAL_PROMPT=0 GIT_HTTP_LOW_SPEED_LIMIT=1000 GIT_HTTP_LOW_SPEED_TIME=30 \
             git clone --depth 1 --branch "${CLO_ABL_TAG}" "${url}" "${dst}"; then
            return 0
        fi
        echo "WARN: failed to fetch CLO ABL baseline from ${url}" >&2
    done
    echo "ERROR: exhausted all mirrors for CLO ABL baseline (${CLO_ABL_COMMIT})" >&2
    return 1
}

if [ ! -d "${CLO_DIR}/QcomModulePkg" ] || \
   [ "$(git -C "${CLO_DIR}" rev-parse HEAD 2>/dev/null || true)" != "${CLO_ABL_COMMIT}" ]; then
    echo "[0/6] Provisioning CLO ABL baseline (${CLO_ABL_TAG}) into ${CLO_DIR}..."
    fetch_clo_abl_commit "${CLO_DIR}"
fi
ACTUAL_CLO_COMMIT="$(git -C "${CLO_DIR}" rev-parse HEAD)"
if [ "${ACTUAL_CLO_COMMIT}" != "${CLO_ABL_COMMIT}" ]; then
    echo "ERROR: ${CLO_DIR} HEAD (${ACTUAL_CLO_COMMIT}) != pinned (${CLO_ABL_COMMIT})" >&2
    exit 1
fi

cd "${MU_DIR}"

if [ ! -d "${WORK_DIR}/mu_libufdt" ]; then
    echo "[0/6] Caching mu_aloha_platforms LibUfdt..."
    git checkout HEAD -- Platforms/QcomModulePkg/Library/LibUfdt
    cp -a Platforms/QcomModulePkg/Library/LibUfdt "${WORK_DIR}/mu_libufdt"
fi

NEED_CLEAN=0
if [ "${CLEAN_BUILD}" -eq 1 ] || \
   [ ! -d "Silicon/QC/Sm8750/QcomPkg" ] || \
   [ ! -d "Platforms/PakalaPkg" ] || \
   [ ! -d "Build/PakalaPkg" ]; then
    NEED_CLEAN=1
fi

NEED_QCOM_SYNC=0
if [ "${NEED_CLEAN}" -eq 1 ] || \
   [ ! -f "Platforms/QcomModulePkg/.clo_tag" ] || \
   [ "$(cat Platforms/QcomModulePkg/.clo_tag)" != "${CLO_ABL_TAG}" ]; then
    NEED_QCOM_SYNC=1
fi

sync_qcom_clo_baseline() {
    echo "      Replacing Platforms/QcomModulePkg with CLO ${CLO_ABL_TAG} baseline..."
    rm -rf Platforms/QcomModulePkg
    mkdir -p Platforms/QcomModulePkg
    if command -v rsync >/dev/null 2>&1; then
        rsync -a \
            --exclude='Library/OpenDice' \
            --exclude='Library/aes' \
            --exclude='Library/lz4' \
            --exclude='Library/FastbootLib/FastbootSSL' \
            --exclude='Application/LinuxLoader/hibernation' \
            --exclude='build.config.*' \
            "${CLO_DIR}/QcomModulePkg/" Platforms/QcomModulePkg/
    else
        cp -a "${CLO_DIR}/QcomModulePkg/." Platforms/QcomModulePkg/
        rm -rf Platforms/QcomModulePkg/Library/OpenDice \
               Platforms/QcomModulePkg/Library/aes \
               Platforms/QcomModulePkg/Library/lz4 \
               Platforms/QcomModulePkg/Library/FastbootLib/FastbootSSL \
               Platforms/QcomModulePkg/Application/LinuxLoader/hibernation \
               Platforms/QcomModulePkg/build.config.*
    fi
    rm -rf Platforms/QcomModulePkg/Library/LibUfdt
    cp -a "${WORK_DIR}/mu_libufdt" Platforms/QcomModulePkg/Library/LibUfdt
    printf '%s\n' "${CLO_ABL_TAG}" > Platforms/QcomModulePkg/.clo_tag
}

echo "[0.5/6] Building freestanding AArch64 no_avb_preinit helper..."
PREINIT_SRC="${REPO_WIN}/scripts/no_avb_preinit.c"
PREINIT_ELF="${WORK_DIR}/no_avb_preinit.elf"
PREINIT_HDR_TMP="${WORK_DIR}/NoAvbPreInitBlob.h.tmp"
PREINIT_HDR_DST="${REPO_WIN}/src_overlay/Platforms/QcomModulePkg/Library/BootLib/NoAvbPreInitBlob.h"
aarch64-linux-gnu-gcc -nostdlib -static -Os -ffreestanding -fno-builtin \
    -fno-pie -no-pie -fno-stack-protector -fno-ident \
    -fno-asynchronous-unwind-tables -fno-unwind-tables \
    -Wl,-e,_start,-z,max-page-size=4096,--build-id=none,-s \
    -o "${PREINIT_ELF}" "${PREINIT_SRC}"
UNDEF_SYMS="$(aarch64-linux-gnu-nm -u "${PREINIT_ELF}" | wc -l)"
if [ "${UNDEF_SYMS}" -ne 0 ]; then
    echo "ERROR: ${PREINIT_ELF} has ${UNDEF_SYMS} undefined symbols!" >&2
    aarch64-linux-gnu-nm -u "${PREINIT_ELF}" >&2
    exit 1
fi
python3 - "${PREINIT_ELF}" "${PREINIT_HDR_TMP}" <<'EOF'
import sys
elf_path, hdr_path = sys.argv[1], sys.argv[2]
data = open(elf_path, "rb").read()
lines = [
    "/* Auto-generated from scripts/no_avb_preinit.c - DO NOT EDIT BY HAND */",
    "#ifndef __NO_AVB_PREINIT_BLOB_H__",
    "#define __NO_AVB_PREINIT_BLOB_H__",
    "",
    f"STATIC CONST UINT8 mNoAvbPreInitElf[{len(data)}] = {{",
]
for i in range(0, len(data), 12):
    chunk = ", ".join(f"0x{b:02X}" for b in data[i:i + 12])
    comma = "," if (i + 12) < len(data) else ""
    lines.append(f"  {chunk}{comma}")
lines.extend([
    "};",
    "",
    "#endif /* __NO_AVB_PREINIT_BLOB_H__ */",
    "",
])
with open(hdr_path, "wb") as f:
    f.write("\n".join(lines).encode("ascii"))
EOF
if [ ! -f "${PREINIT_HDR_DST}" ] || ! cmp -s "${PREINIT_HDR_TMP}" "${PREINIT_HDR_DST}"; then
    cp -f "${PREINIT_HDR_TMP}" "${PREINIT_HDR_DST}"
    echo "      Updated NoAvbPreInitBlob.h ($(wc -c < "${PREINIT_ELF}") bytes)."
else
    echo "      NoAvbPreInitBlob.h unchanged ($(wc -c < "${PREINIT_ELF}") bytes)."
fi

echo "[0.6/6] Generating FastbootVersionInfo.h (VERSION + commit count + Git SHA1)..."
FB_VER_TMP="${WORK_DIR}/FastbootVersionInfo.h.tmp"
FB_VER_DST="${REPO_WIN}/src_overlay/Platforms/QcomModulePkg/Library/BootLib/FastbootVersionInfo.h"
IS_SHALLOW="$(git -C "${REPO_WIN}" -c safe.directory="${REPO_WIN}" rev-parse --is-shallow-repository 2>/dev/null || echo "true")"
if [ "${IS_SHALLOW}" = "true" ] && [ "${ALLOW_SHALLOW_VERSION:-0}" != "1" ]; then
    echo "ERROR: Shallow git clone detected; fetch-depth=0 is required for commit-count versionCode (or set ALLOW_SHALLOW_VERSION=1)." >&2
    exit 1
fi
PABL_FB_VERSION_CODE="${PABL_FB_VERSION_CODE:-$(git -C "${REPO_WIN}" -c safe.directory="${REPO_WIN}" rev-list --count HEAD 2>/dev/null || echo "")}"
if ! echo "${PABL_FB_VERSION_CODE}" | grep -Eq '^[1-9][0-9]*$'; then
    echo "ERROR: Invalid PABL_FB_VERSION_CODE '${PABL_FB_VERSION_CODE}' (expected positive integer from git rev-list --count HEAD)." >&2
    exit 1
fi
if [ -n "${PABL_FB_VERSION_NAME:-}" ]; then
    VER_NAME_RAW="${PABL_FB_VERSION_NAME}"
elif [ -f "${REPO_WIN}/VERSION" ]; then
    VER_NAME_RAW="$(tr -d '\r\n' < "${REPO_WIN}/VERSION" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
else
    echo "ERROR: Missing ${REPO_WIN}/VERSION file." >&2
    exit 1
fi
if ! echo "${VER_NAME_RAW}" | grep -Eq '^v[0-9]+\.[0-9]+\.[0-9]+(-(rc[0-9]+|dev|beta))?$'; then
    echo "ERROR: Invalid VERSION '${VER_NAME_RAW}' (expected vx.y.z[-rc1|-rc2|-dev|-beta])." >&2
    exit 1
fi
PABL_FB_VERSION_NAME="${VER_NAME_RAW}"
GIT_SHA1="$(git -C "${REPO_WIN}" -c safe.directory="${REPO_WIN}" rev-parse --short HEAD 2>/dev/null || echo "unknown")"
BUILD_DATE="$(date '+%Y-%m-%d')"
PABL_FB_VERSION_STR="${PABL_FB_VERSION_NAME} (#${PABL_FB_VERSION_CODE}, ${GIT_SHA1}, ${BUILD_DATE})"
cat > "${FB_VER_TMP}" <<EOF
/* Auto-generated by scripts/build_pakala.sh - DO NOT EDIT BY HAND */
#ifndef __FASTBOOT_VERSION_INFO_H__
#define __FASTBOOT_VERSION_INFO_H__

#define PABL_FB_VERSION_CODE     ${PABL_FB_VERSION_CODE}U
#define PABL_FB_VERSION_CODE_STR "${PABL_FB_VERSION_CODE}"
#define PABL_FB_VERSION_NAME     "${PABL_FB_VERSION_NAME}"
#define PABL_FB_GIT_SHA1         "${GIT_SHA1}"
#define PABL_FB_BUILD_DATE       "${BUILD_DATE}"
#define PABL_FB_VERSION_STR      "${PABL_FB_VERSION_STR}"

#endif /* __FASTBOOT_VERSION_INFO_H__ */
EOF
if [ ! -f "${FB_VER_DST}" ] || ! cmp -s "${FB_VER_TMP}" "${FB_VER_DST}"; then
    cp -f "${FB_VER_TMP}" "${FB_VER_DST}"
    echo "      Updated FastbootVersionInfo.h: ${PABL_FB_VERSION_STR}"
else
    echo "      FastbootVersionInfo.h unchanged: ${PABL_FB_VERSION_STR}"
fi

if [ "${NEED_CLEAN}" -eq 1 ]; then
    echo "[1/6] Clean sync: Silicon/QC/Sm8750, PakalaPkg, QcomModulePkg (${CLO_ABL_TAG}), Build/PakalaPkg, and src_overlay..."
    rm -rf Silicon/QC/Sm8750/QcomPkg Platforms/PakalaPkg Build/PakalaPkg
    mkdir -p Silicon/QC/Sm8750
    cp -a Silicon/QC/Sm8850/QcomPkg Silicon/QC/Sm8750/QcomPkg
    sync_qcom_clo_baseline
    if command -v rsync >/dev/null 2>&1; then
        rsync -a --exclude=patches "${REPO_WIN}/src_overlay/." .
    else
        cp -a "${REPO_WIN}/src_overlay/." .
        rm -rf "${MU_DIR}/patches"
    fi
else
    echo "[1/6] Incremental sync: updating changed files from src_overlay (keeping Build/PakalaPkg)..."
    if [ "${NEED_QCOM_SYNC}" -eq 1 ]; then
        sync_qcom_clo_baseline
    fi
    if command -v rsync >/dev/null 2>&1; then
        rsync -a --exclude=patches "${REPO_WIN}/src_overlay/." .
    else
        cp -au "${REPO_WIN}/src_overlay/." .
        rm -rf "${MU_DIR}/patches"
    fi
fi

echo "[2/6] Exporting QcomModulePkg patch (delta vs CLO ${CLO_ABL_TAG})..."
mkdir -p "${REPO_WIN}/src_overlay/patches"
PATCH_TMP="$(mktemp)"
: > "${PATCH_TMP}"
if [ -d "${REPO_WIN}/src_overlay/Platforms/QcomModulePkg" ]; then
    while IFS= read -r rel; do
        clo_f="${CLO_DIR}/QcomModulePkg/${rel}"
        cur_f="Platforms/QcomModulePkg/${rel}"
        if [ -f "${clo_f}" ]; then
            diff -u --label "a/QcomModulePkg/${rel}" --label "b/QcomModulePkg/${rel}" "${clo_f}" "${cur_f}" >> "${PATCH_TMP}" || [ $? -eq 1 ]
        else
            diff -u --label "a/QcomModulePkg/${rel}" --label "b/QcomModulePkg/${rel}" /dev/null "${cur_f}" >> "${PATCH_TMP}" || [ $? -eq 1 ]
        fi
    done < <(cd "${REPO_WIN}/src_overlay/Platforms/QcomModulePkg" && find . -type f | sed 's|^\./||' | sort)
fi
mv -f "${PATCH_TMP}" "${REPO_WIN}/src_overlay/patches/qcom_fastboot_esp_menu.patch"

echo "[3/6] Initializing required submodules..."
SUBMODS=(
    "Binaries"
    "Common/MU_OEM_SAMPLE"
    "Common/MU"
    "Features/CONFIG"
    "Features/DFCI"
    "MU_BASECORE"
    "Platforms/OpensslPkg/Library/OpensslLib/openssl"
    "Platforms/MbedTlsPkg/Library/MbedTlsLib/mbedtls"
    "Platforms/CranePkg"
)
NEED_SETUP=0
for sm in "${SUBMODS[@]}"; do
    if [ ! -e "${sm}/.git" ]; then
        NEED_SETUP=1
        break
    fi
done

if [ "${NEED_SETUP}" -eq 1 ]; then
    if ! python3 Platforms/PakalaPkg/PlatformBuildNoSb.py --setup; then
        echo "stuart --setup returned non-zero; falling back to per-submodule init..."
        for sm in "${SUBMODS[@]}"; do
            if [ ! -e "${sm}/.git" ]; then
                git submodule update --init --depth 1 "${sm}" || git submodule update --init "${sm}"
            fi
        done
        # Recursive init for needed nested submodules
        git submodule update --init --recursive --depth 1 MU_BASECORE Common/MU Common/MU_OEM_SAMPLE Features/CONFIG Features/DFCI || \
            git submodule update --init --recursive MU_BASECORE Common/MU Common/MU_OEM_SAMPLE Features/CONFIG Features/DFCI
    fi
fi

echo "[4/6] Running stuart_update (if extdeps missing) and checking BaseTools..."
if [ ! -d "MU_BASECORE/BaseTools/Bin/Mu-Basetools_extdep" ] || [ "${FORCE_UPDATE:-0}" -eq 1 ]; then
    python3 Platforms/PakalaPkg/PlatformBuildNoSb.py --update
fi
if [ ! -x "MU_BASECORE/BaseTools/Source/C/bin/GenFv" ]; then
    make -C MU_BASECORE/BaseTools -j"$(nproc)"
fi

echo "[5/6] Building BootShim (UEFI_BASE=0xFF300000, UEFI_SIZE=0x00400000)..."
if [ "${NEED_CLEAN}" -eq 0 ] && [ -f "BootShim/BootShim.bin" ]; then
    echo "Incremental mode: BootShim/BootShim.bin exists, skipping BootShim rebuild."
else
    chmod +x build_boot_shim.sh
    ./build_boot_shim.sh -b 0xFF300000 -s 0x00400000
fi
ls -la BootShim/BootShim.bin

echo "[6/6] Building PakalaPkg NoSb for oneplus-hummer (V4 image only)..."
if [ "${NEED_CLEAN}" -eq 1 ]; then
    rm -rf Build/PakalaPkg
fi
python3 Platforms/PakalaPkg/PlatformBuildNoSb.py TARGET=DEBUG TARGET_DEVICE=oneplus-hummer

cp -f Build/PakalaPkg/DEBUG_CLANGPDB/FV/SM8750_EFI.fd "${OUT_DIR}/SM8750_EFI_HUMMER_NOSB.fd"

python3 PythonLibs/mkbootimg.py \
    --header_version 4 \
    --kernel Build/PakalaPkg/bootpayload.bin \
    -o Build/PakalaPkg/oneplus-hummer_v4.img \
    --pagesize 4096 \
    --os_version 15.0.0 \
    --os_patch_level 2025-12-01 \
    --cmdline "pabl_noavb_pad_012345 pabl.root=1"

# Clean stale outputs
rm -f "${OUT_DIR}"/uefi_tb522_* \
      "${OUT_DIR}"/uefi_hummer_nosb_v3*.img \
      "${OUT_DIR}"/uefi_hummer_nosb_v4_r*.img \
      "${OUT_DIR}/uefi_rm10_repro_v3.img" \
      "${OUT_DIR}/SM8750_EFI_TB522_NOSB.fd" \
      "${OUT_DIR}/SM8750_EFI_RM10_NOSB.fd" 2>/dev/null || true

cp -f Build/PakalaPkg/oneplus-hummer_v4.img "${OUT_DIR}/uefi_hummer_nosb_v4.img"

if [ "${BUILD_MODULE:-1}" -eq 1 ]; then
    echo "[7/7] Building Android OTA Bridge module (if NDK available)..."
    if [ -n "${NDK_BIN:-}" ] || \
       [ -d "/home/user/ndk/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin" ] || \
       [ -n "${ANDROID_NDK_LATEST_HOME:-}" ] || \
       [ -n "${ANDROID_NDK_HOME:-}" ] || \
       [ -d "/usr/local/lib/android/sdk/ndk" ]; then
        bash "${REPO_WIN}/android_ota/build_module.sh"
        cp -f "${REPO_WIN}/android_ota/output/pabl_ota_bridge.zip" "${OUT_DIR}/pabl_ota_bridge.zip"
    else
        echo "WARN: Android NDK not found; skipping android_ota/build_module.sh." >&2
    fi
fi

if [ "${GENERATE_UPDATE_JSON:-1}" -eq 1 ]; then
    echo "[8/8] Generating output/update.json..."
    python3 "${REPO_WIN}/scripts/generate_update_json.py" \
        --pabl-img "${OUT_DIR}/uefi_hummer_nosb_v4.img" \
        --out "${OUT_DIR}/update.json"
fi

echo "=== BUILD COMPLETE ==="
ls -lh "${OUT_DIR}"
