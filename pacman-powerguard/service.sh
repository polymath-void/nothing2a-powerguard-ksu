#!/system/bin/sh
# PowerGuard late_start service

MODDIR=${0%/*}

until [ "$(getprop sys.boot_completed)" = "1" ]; do
    sleep 2
done
sleep 3

mkdir -p "$MODDIR/state" "$MODDIR/logs" "$MODDIR/bin"
chmod 755 "$MODDIR"/*.sh "$MODDIR/bin"/* 2>/dev/null

. "$MODDIR/common.sh"

save_orig_hw
save_orig_settings

# Spawn the daemon BEFORE profile application: doze verification may retry for up to 60 s
# (D-31) and must never delay the hardware loop or the wake/sleep detection.
nohup "$MODDIR/daemon.sh" </dev/null >/dev/null 2>&1 &

PROFILE=$(cat "$PROFILE_FILE" 2>/dev/null || echo auto)
if [ "$PROFILE" = "auto" ]; then
    do_apply balanced
    echo auto > "$PROFILE_FILE"
else
    apply_profile "$PROFILE"
fi

log "service done (profile=$PROFILE, daemon spawned)"
