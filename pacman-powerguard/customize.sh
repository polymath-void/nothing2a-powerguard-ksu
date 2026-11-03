#!/system/bin/sh
# PowerGuard install script (v1.4)

ui_print "- PowerGuard v1.4 for Pacman (MT6886 / Dimensity 7200 Pro)"
ui_print "- Hybrid C Engine: sub-microsecond atomic sysfs control"
ui_print "- Safety: No dynamic swapoff, separated boot snapshots, thermal hysteresis"
ui_print "- Default: AUTO mode (charging->perf, screen off->battery, awake->balanced)"

set_perm_recursive "$MODPATH" 0 0 0755 0644
for f in common.sh service.sh post-fs-data.sh action.sh uninstall.sh daemon.sh; do
    set_perm "$MODPATH/$f" 0 0 0755
done
if [ -f "$MODPATH/bin/pg_ctl" ]; then
    set_perm "$MODPATH/bin/pg_ctl" 0 0 0755
fi

[ -f "$MODPATH/profile" ] || echo auto > "$MODPATH/profile"
mkdir -p "$MODPATH/state" "$MODPATH/logs" "$MODPATH/bin"
