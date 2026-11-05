# ARCHITECTURE — PowerGuard Core (v2.0)

Device binding: Nothing Phone 2a `Pacman`/A142 · MT6886 Dimensity 7200 Pro ·
Android 16 (SDK 36) · KernelSU (uid 0, `u:r:ksu:s0`) · A/B slot `_a` ·
bootloader unlocked (vboot orange).

## Design Principles (v2.0)
1. **Pure Native C Daemon (`pg_ctl daemon`)**: The runtime loop is fully self-contained in compiled C. All wake/sleep and charging state transitions execute via direct atomic `open`/`write` kernel sysfs calls (< 40µs latency). **Zero Java VM (`app_process`) spawns on lock/unlock**, eradicating system-server lock contention and 27-second wake lag.
2. **Kernel OPP WriteCache Safety**: MediaTek's `mtk-cpufreq-hw` limits steady-state OPP ceilings dynamically (e.g. 1.9 GHz on Little cores, 2.3 GHz on Big cores). `WriteCache` prevents continuous repeated writes to clipped sysfs nodes, completely eliminating sysfs write interrupts and kernel spinlock thrashing.
3. **Display & Brightness Sovereignty**: PowerGuard NEVER modifies `screen_brightness_mode`. Adaptive brightness is preserved continuously across all profiles and boot states, preventing ambient lux recalibration jitter.
4. **Separated Snapshot Lifecycle & Deduplication**: Hardware sysfs snapshots occur in `post-fs-data.sh` with duplicate append guards (`cpu_up=` gate). Android framework settings snapshots occur strictly after `sys.boot_completed=1` in `service.sh`. Factory CPU maximums (2.0 GHz / 2.8 GHz) are locked in `orig.conf` to guarantee true hardware restoration.
5. **Zero Dynamic Swapoff**: Memory topology remains static during profile switching, preserving the `/dev/block/loop44` writeback device and eliminating OOM freeze vectors.
6. **Multi-Zone Thermal Hysteresis**: Dual-zone monitoring (Battery: 43.0°C trip / 39.5°C clear; SoC Die: 70.0°C trip / 56.0°C clear) with automated charge bypass (`/sys/class/power_supply/battery/disable`) under thermal strain.

## Components & Lifecycle

```
KSU install      customize.sh        perms, default profile=auto, sets 0755 bin/pg_ctl
boot (early)     post-fs-data.sh     save_orig_hw FIRST → apply_io(512) + apply_vm
                                     (no settings calls: system_server not running)
boot (late)      service.sh          wait sys.boot_completed → save_orig_settings
                                     → apply active profile → spawn daemon.sh (nohup)
daemon launcher  daemon.sh           exec "$BIN" daemon "$MODDIR" (hands off to pure C)
core daemon      bin/pg_ctl          Native C Bionic ELF:
                                     - 2µs screen probe via /sys/class/leds/lcd-backlight/brightness
                                     - Sub-40µs sysfs mutations with WriteCache
                                     - Multi-zone thermal hysteresis + charge bypass
user             action.sh           cycle: battery → balanced → performance → auto → battery
uninstall        uninstall.sh        kill daemon PID → restore_all → rm logs/pid
common.sh        common.sh           core logic + cached settings writes + fallback handlers
```

## Auto Mode State Machine (pg_ctl daemon)

```
priority:  thermal guard: trip (batt >= 430 | soc >= 70000) → battery (holds until batt <= 395 & soc <= 56000)
           usb/online == 1                                  → performance (uncapped burst)
           is_screen_awake() == 0                           → sleep (1.2GHz / 1.4GHz caps, cpuset 0-1, 692MHz GPU)
           otherwise                                        → balanced (full 2.0/2.8GHz headroom, 1ms sugov, 905MHz GPU)
manual:    profile != "auto" → daemon stands down (LAST reset, no auto mutations)
drift:     every 300th tick (600s) heals hardware profile idempotently through WriteCache
```
