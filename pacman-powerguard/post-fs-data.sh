#!/system/bin/sh
# Early, safe tunables only - no zram resize here (races init swapon).
# Hardware sysfs snapshot ONLY (post-fs-data runs before system_server / SettingsProvider).

MODDIR=${0%/*}
. "$MODDIR/common.sh"

save_orig_hw   # MUST snapshot hardware sysfs before any mutation

apply_io 512
apply_vm 6000 3000 25 100
log "post-fs-data: hw snapshot ensured, io(512)+vm applied"
