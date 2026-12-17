#!/system/bin/sh
SKIPUNZIP=0

ui_print "- Installing PABL-FB OTA Bridge"

set_perm_recursive "$MODPATH" 0 0 0755 0644
set_perm "$MODPATH/bin/pabl_otad" 0 0 0755
set_perm "$MODPATH/system/bin/update_engine" 0 2000 0755 u:object_r:update_engine_exec:s0
set_perm "$MODPATH/system/lib64/libpabl_ue_hook.so" 0 0 0644 u:object_r:system_lib_file:s0

mkdir -p /data/adb/pabl_ota/pinned \
         /data/adb/pabl_ota/stock/slot_a \
         /data/adb/pabl_ota/stock/slot_b \
         /data/adb/pabl_ota/work \
         /data/adb/pabl_ota/logs

if [ ! -f /data/adb/pabl_ota/config.conf ]; then
    cat <<'EOF' > /data/adb/pabl_ota/config.conf
# Comma-separated partitions to shadow on active slot and backfill from pinned/ on target slot.
# Note: init_boot is auto-archived on OTA and patched via ksud boot-patch --ota --kmi <kmi> --flash.
pinned_partitions=abl,xbl
# Require OEM AVB public key SHA-256 continuity on boot_<target> before migration (FBE safety).
check_oem_pubkey=1
# Set to 1 to install /data/adb/pabl_ota/pinned/pabl_fb.img instead of copying front PABL-FB from active slot.
use_pinned_pabl_fb=0
# Automatically run `ksud boot-patch --ota --kmi <kmi> --flash` during OTA migration (fail-closed).
ksud_patch_ota=1
# KMI version passed to ksud boot-patch (`auto` uses `ksud boot-info current-kmi` / uname, e.g. android15-6.6).
ksud_kmi=auto
# Update manifest JSON URL checked by the minimal WebUI.
update_manifest_url=https://raw.githubusercontent.com/WASDDestroy/tb522fu-edk2-bootloader/main/update.json
EOF
fi

rm -f /data/adb/pabl_ota/last_error.txt

ui_print "- Capturing working NO_AVB abl/xbl from active slot into pinned/..."
if PABL_MODULE_PROP="$MODPATH/module.prop" "$MODPATH/bin/pabl_otad" capture-pinned; then
    ui_print "- Full OTA is ready immediately (target slot self-heals to CLEAN stock after 1st Full OTA)."
else
    ui_print "! Warning: capture-pinned could not run in installer; daemon will retry at boot."
    PABL_MODULE_PROP="$MODPATH/module.prop" "$MODPATH/bin/pabl_otad" update-prop 2>/dev/null || true
fi

ui_print "- Data directory ready: /data/adb/pabl_ota"
ui_print "- For immediate Incremental OTA on the current OS build, import genuine unmodified stock abl/xbl via:"
ui_print "  pabl_otad init-baseline --stock-abl <clean_abl.img> --stock-xbl <clean_xbl.img>"
ui_print "- Do NOT dump replaced live partitions into stock/ (pabl_otad refuses dirty baselines)."
