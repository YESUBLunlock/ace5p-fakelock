#!/system/bin/sh
MODDIR="${0%/*}"
RUN_DIR="/dev/pabl_ota"
LOG_DIR="/data/adb/pabl_ota/logs"

mkdir -p "$RUN_DIR" "$LOG_DIR"
chmod 0755 "$RUN_DIR"

if [ ! -e "$RUN_DIR/update_engine.real" ] && [ -x /system/bin/update_engine ]; then
    touch "$RUN_DIR/update_engine.real"
    chmod 0755 "$RUN_DIR/update_engine.real"
    mount --bind /system/bin/update_engine "$RUN_DIR/update_engine.real"
    mount -o remount,ro,bind "$RUN_DIR/update_engine.real" 2>/dev/null || true
fi

if [ -x "$MODDIR/bin/pabl_otad" ]; then
    cp -f "$MODDIR/bin/pabl_otad" "$RUN_DIR/pabl_otad"
    chmod 0755 "$RUN_DIR/pabl_otad"
    "$RUN_DIR/pabl_otad" daemon >/dev/null 2>&1 &
fi
