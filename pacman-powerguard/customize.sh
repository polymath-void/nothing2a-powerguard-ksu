#!/system/bin/sh
# PowerGuard install script (v2.0)

ui_print "- PowerGuard v2.0 for Pacman (MT6886 / Dimensity 7200 Pro)"
ui_print "- Zero-Latency Hybrid Engine: Pure Native C Daemon (zero Java VM spawns)"
ui_print "- Protection: Zero auto-brightness clobbering, instant screen wake response"
ui_print "- Safety: No dynamic swapoff, separated boot snapshots, multi-zone thermal hysteresis"
ui_print "- Default: AUTO mode (charging->perf, screen off->sleep, awake->balanced)"

set_perm_recursive "$MODPATH" 0 0 0755 0644
for f in common.sh service.sh post-fs-data.sh action.sh uninstall.sh daemon.sh _selftest.sh; do
    set_perm "$MODPATH/$f" 0 0 0755
done
if [ -f "$MODPATH/bin/pg_ctl" ]; then
    set_perm "$MODPATH/bin/pg_ctl" 0 0 0755
fi

[ -f "$MODPATH/profile" ] || echo auto > "$MODPATH/profile"
mkdir -p "$MODPATH/state" "$MODPATH/logs" "$MODPATH/bin"
