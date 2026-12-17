#!/system/bin/sh
MODDIR="${0%/*}"
LOG_FILE="/data/adb/pabl_ota/logs/service.log"

while [ "$(getprop sys.boot_completed)" != "1" ]; do
    sleep 1
done

mkdir -p /data/adb/pabl_ota/logs
"$MODDIR/bin/pabl_otad" update-prop >/dev/null 2>&1 || true
"$MODDIR/bin/pabl_otad" sync-rtc-anchor >/dev/null 2>&1 || true
{
    date
    "$MODDIR/bin/pabl_otad" status
} >"$LOG_FILE" 2>&1
