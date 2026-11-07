#!/system/bin/sh
# Early, safe tunables only - no zram resize here (races init swapon).
# Hardware sysfs snapshot ONLY (post-fs-data runs before system_server / SettingsProvider).

MODDIR=${0%/*}
. "$MODDIR/common.sh"

save_orig_hw   # MUST snapshot hardware sysfs before any mutation

# Never mutate before a validated baseline exists (D-32: a capture taken after mutation
# becomes the "stock" value that uninstall restores).
if [ -f "$PERSIST_DIR/.hw_saved" ]; then
    apply_io 512
    apply_vm 6000 3000 25 100
    log "post-fs-data: hw snapshot ensured, io(512)+vm applied"
else
    log "post-fs-data: baseline deferred (sensors not ready); io/vm NOT applied yet"
fi
