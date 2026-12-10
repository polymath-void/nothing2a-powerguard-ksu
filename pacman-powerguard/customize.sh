#!/system/bin/sh
# PowerGuard install script (v3.1)

ui_print "- PowerGuard v3.1 for Pacman (MT6886 / Dimensity 7200 Pro)"
ui_print "- Pure battery savings: state-scoped CPU/GPU/cpuset/Doze/sleep profiles"
ui_print "- Native C daemon: zero Java VM spawns on wake/sleep; verified sysfs writes"
ui_print "- Multi-zone thermal throttling for CPU/GPU; zero charging/fuel-gauge mutations"
ui_print "- Protection: Zero auto-brightness clobbering, persistent stock snapshots"
ui_print "- Default: AUTO mode (charging->perf, screen off/AOD->sleep, awake->balanced)"

set_perm_recursive "$MODPATH" 0 0 0755 0644
for f in common.sh service.sh post-fs-data.sh action.sh uninstall.sh daemon.sh _selftest.sh; do
    set_perm "$MODPATH/$f" 0 0 0755
done
if [ -f "$MODPATH/bin/pg_ctl" ]; then
    set_perm "$MODPATH/bin/pg_ctl" 0 0 0755
fi

mkdir -p /data/adb/pacman-powerguard "$MODPATH/state" "$MODPATH/logs" "$MODPATH/bin"
[ -f "/data/adb/pacman-powerguard/profile" ] || echo auto > "/data/adb/pacman-powerguard/profile"
