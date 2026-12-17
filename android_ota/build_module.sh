#!/usr/bin/env bash
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

discover_ndk_bin() {
    local candidates=()
    if [[ -n "${NDK_BIN:-}" ]]; then
        candidates+=("$NDK_BIN")
    fi
    if [[ -d "/home/user/ndk/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin" ]]; then
        candidates+=("/home/user/ndk/android-ndk-r29/toolchains/llvm/prebuilt/linux-x86_64/bin")
    fi
    if [[ -n "${ANDROID_NDK_LATEST_HOME:-}" ]]; then
        candidates+=("${ANDROID_NDK_LATEST_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin")
    fi
    if [[ -n "${ANDROID_NDK_HOME:-}" ]]; then
        candidates+=("${ANDROID_NDK_HOME}/toolchains/llvm/prebuilt/linux-x86_64/bin")
    fi
    if [[ -d "/usr/local/lib/android/sdk/ndk" ]]; then
        while IFS= read -r d; do
            candidates+=("${d}/toolchains/llvm/prebuilt/linux-x86_64/bin")
        done < <(find /usr/local/lib/android/sdk/ndk -mindepth 1 -maxdepth 1 -type d | sort -rV)
    fi
    for c in "${candidates[@]}"; do
        if [[ -d "$c" ]]; then
            echo "$c"
            return 0
        fi
    done
    return 1
}

NDK_BIN="$(discover_ndk_bin || true)"
if [[ -z "$NDK_BIN" || ! -d "$NDK_BIN" ]]; then
    echo "ERROR: Android NDK LLVM bin directory not found (checked NDK_BIN, /home/user/ndk/android-ndk-r29, ANDROID_NDK_*)" >&2
    exit 1
fi

CC=""
CXX=""
if [[ -x "${NDK_BIN}/aarch64-linux-android35-clang" && -x "${NDK_BIN}/aarch64-linux-android35-clang++" ]]; then
    CC="${NDK_BIN}/aarch64-linux-android35-clang"
    CXX="${NDK_BIN}/aarch64-linux-android35-clang++"
else
    for api in 36 35 34 33 32 31 30; do
        if [[ -x "${NDK_BIN}/aarch64-linux-android${api}-clang" && -x "${NDK_BIN}/aarch64-linux-android${api}-clang++" ]]; then
            CC="${NDK_BIN}/aarch64-linux-android${api}-clang"
            CXX="${NDK_BIN}/aarch64-linux-android${api}-clang++"
            break
        fi
    done
fi

if [[ -z "$CC" || -z "$CXX" ]]; then
    echo "ERROR: AArch64 Android NDK clang compiler (>= API 30) not found in $NDK_BIN" >&2
    exit 1
fi
echo "Using NDK compilers: $CC"

BUILD_DIR="$SCRIPT_DIR/build"
STAGE_DIR="$BUILD_DIR/module_stage"
OUT_DIR="$SCRIPT_DIR/output"

IS_SHALLOW="$(git -C "$REPO_ROOT" -c safe.directory="$REPO_ROOT" rev-parse --is-shallow-repository 2>/dev/null || echo "true")"
if [[ "$IS_SHALLOW" == "true" && "${ALLOW_SHALLOW_VERSION:-0}" != "1" ]]; then
    echo "ERROR: Shallow git clone detected; fetch-depth=0 is required for commit-count versionCode." >&2
    exit 1
fi
MOD_VERSION_CODE="${MOD_VERSION_CODE:-$(git -C "$REPO_ROOT" -c safe.directory="$REPO_ROOT" rev-list --count HEAD 2>/dev/null || echo "")}"
if ! echo "$MOD_VERSION_CODE" | grep -Eq '^[1-9][0-9]*$'; then
    echo "ERROR: Invalid MOD_VERSION_CODE '$MOD_VERSION_CODE'." >&2
    exit 1
fi
if [[ ! -f "$REPO_ROOT/VERSION" ]]; then
    echo "ERROR: Missing $REPO_ROOT/VERSION" >&2
    exit 1
fi
MOD_VERSION_NAME="$(tr -d '\r\n' < "$REPO_ROOT/VERSION" | sed 's/^[[:space:]]*//;s/[[:space:]]*$//')"
if ! echo "$MOD_VERSION_NAME" | grep -Eq '^v[0-9]+\.[0-9]+\.[0-9]+(-(rc[0-9]+|dev|beta))?$'; then
    echo "ERROR: Invalid VERSION '$MOD_VERSION_NAME' (expected vx.y.z[-rc1|-rc2|-dev|-beta])." >&2
    exit 1
fi

rm -rf "$BUILD_DIR"
mkdir -p "$BUILD_DIR" "$OUT_DIR"
cp -a "$SCRIPT_DIR/module_template" "$STAGE_DIR"
mkdir -p "$STAGE_DIR/bin" "$STAGE_DIR/system/bin" "$STAGE_DIR/system/lib64" "$STAGE_DIR/webroot"

sed -i "s/^version=.*/version=${MOD_VERSION_NAME}/" "$STAGE_DIR/module.prop"
sed -i "s/^versionCode=.*/versionCode=${MOD_VERSION_CODE}/" "$STAGE_DIR/module.prop"
rm -f "$STAGE_DIR/action.sh"

COMMON_CFLAGS=(-O2 -Wall -Wextra -Werror -fPIE -mbranch-protection=standard -I"$SCRIPT_DIR/src")
COMMON_LDFLAGS=(-pie)

echo "[1/5] Building pabl_ue_shim (AArch64)..."
"$CC" "${COMMON_CFLAGS[@]}" "${COMMON_LDFLAGS[@]}" \
    "$SCRIPT_DIR/src/pabl_ue_shim.c" \
    -o "$STAGE_DIR/system/bin/update_engine"

echo "[2/5] Building libpabl_ue_hook.so (AArch64)..."
"$CXX" -O2 -Wall -Wextra -Werror -std=c++20 -fPIC -shared -mbranch-protection=standard \
    "$SCRIPT_DIR/src/pabl_ue_hook.cpp" \
    -lbinder_ndk -ldl -llog \
    -o "$STAGE_DIR/system/lib64/libpabl_ue_hook.so"

echo "[3/5] Building pabl_otad (AArch64)..."
"$CC" "${COMMON_CFLAGS[@]}" "${COMMON_LDFLAGS[@]}" -pthread \
    "$SCRIPT_DIR/src/pabl_otad.c" \
    "$SCRIPT_DIR/src/trailing_boot_host.c" \
    "$SCRIPT_DIR/src/misc_hint.c" \
    "$SCRIPT_DIR/src/crypto_util.c" \
    -lz \
    -o "$STAGE_DIR/bin/pabl_otad"

echo "[4/5] Building and running host test binaries..."
clang -O2 -Wall -Wextra -Werror -I"$SCRIPT_DIR/src" \
    "$SCRIPT_DIR/src/test_lossless_roundtrip.c" \
    "$SCRIPT_DIR/src/trailing_boot_host.c" \
    "$SCRIPT_DIR/src/crypto_util.c" \
    -lz \
    -o "$BUILD_DIR/test_lossless_roundtrip"
clang -O2 -Wall -Wextra -Werror -I"$SCRIPT_DIR/src" \
    "$SCRIPT_DIR/src/test_misc_hint.c" \
    "$SCRIPT_DIR/src/misc_hint.c" \
    "$SCRIPT_DIR/src/crypto_util.c" \
    -o "$BUILD_DIR/test_misc_hint"
clang -O2 -Wall -Wextra -Werror -I"$SCRIPT_DIR/src" \
    "$SCRIPT_DIR/src/test_flash_pabl.c" \
    "$SCRIPT_DIR/src/trailing_boot_host.c" \
    "$SCRIPT_DIR/src/crypto_util.c" \
    -lz \
    -o "$BUILD_DIR/test_flash_pabl"
"$BUILD_DIR/test_misc_hint"
"$BUILD_DIR/test_flash_pabl"

echo "[5/5] Verifying ELF symbols & BTI and packaging ZIP..."
READELF_BIN="$(command -v llvm-readelf || echo "${NDK_BIN}/llvm-readelf")"
"$READELF_BIN" -n "$STAGE_DIR/system/bin/update_engine" "$STAGE_DIR/system/lib64/libpabl_ue_hook.so" "$STAGE_DIR/bin/pabl_otad" | grep -E "File:|BTI|PAC" || true
"$READELF_BIN" -Ws "$STAGE_DIR/system/lib64/libpabl_ue_hook.so" | grep "_ZN4aidl7android8hardware4boot13BpBootControl17setActiveBootSlotEi"

chmod 0755 "$STAGE_DIR/bin/pabl_otad" "$STAGE_DIR/system/bin/update_engine" "$STAGE_DIR/webroot" \
    "$STAGE_DIR/post-fs-data.sh" "$STAGE_DIR/service.sh" "$STAGE_DIR/customize.sh" "$STAGE_DIR/uninstall.sh"
chmod 0644 "$STAGE_DIR/system/lib64/libpabl_ue_hook.so" "$STAGE_DIR/module.prop" "$STAGE_DIR/sepolicy.rule" "$STAGE_DIR/webroot/index.html"

ZIP_PATH="$OUT_DIR/pabl_ota_bridge.zip"
rm -f "$ZIP_PATH"
(cd "$STAGE_DIR" && python3 -c "
import os, zipfile
out = '$ZIP_PATH'
with zipfile.ZipFile(out, 'w', zipfile.ZIP_DEFLATED) as zf:
    for root, dirs, files in os.walk('.'):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(root, f)
            arc = os.path.relpath(p, '.')
            zf.write(p, arc)
print('Created', out, os.path.getsize(out), 'bytes')
")
