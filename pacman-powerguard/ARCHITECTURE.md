# ARCHITECTURE — PowerGuard Core (v2.1)

Device binding: Nothing Phone 2a `Pacman`/A142 · MT6886 Dimensity 7200 Pro ·
Android 16 (SDK 36) · KernelSU (uid 0, `u:r:ksu:s0`) · A/B slot `_a` ·
bootloader unlocked (vboot orange).

## Design Principles (v2.1)
1. **Pure Native C Daemon (`pg_ctl daemon`)**: The runtime loop is fully self-contained in compiled C. All wake/sleep and charging state transitions execute via direct atomic `open`/`write` kernel sysfs calls (< 40µs latency). **Zero Java VM (`app_process`) spawns on lock/unlock**, eradicating system-server lock contention and 27-second wake lag.
2. **Kernel OPP WriteCache Safety with Drift Re-Assertion**: MediaTek's `mtk-cpufreq-hw` limits steady-state OPP ceilings dynamically (e.g. 1.9 GHz on Little cores, 2.3 GHz on Big cores). `WriteCache` tracks both attempted value and kernel readback: identical readbacks (hardware clamps) are skipped; external overrides (PowerHAL drift) are detected and re-asserted.
3. **Display & Brightness Sovereignty**: PowerGuard NEVER modifies `screen_brightness_mode`. Adaptive brightness is preserved continuously across all profiles and boot states, preventing ambient lux recalibration jitter.
4. **Always-On Display (AOD) Awareness**: Sub-50ns property read (`debug.tracing.screen_state`): `STATE_ON` (2) triggers interactive awake; `STATE_DOZE` (3) / `STATE_DOZE_SUSPEND` (4) / `STATE_OFF` (1) enter low-power sleep mode with hardware backlight/DPMS fallback.
5. **Smart Battery Protection & Immediate Charge Cycle**: Default 80% ceiling with 75% resume threshold prevents battery chemical wear during overnight charging. If an immediate 100% full charge is needed, a one-shot override (`charge_full`) charges all the way to 100% and automatically resets once unplugged.
6. **KernelSU Interactive Action Cockpit**: `action.sh` delegates to native C (`pg_ctl action`), providing a live system telemetry dashboard and interactive STDIN polling menu (advance profile, toggle full charge, toggle charge limit, run drift audit) with a 3.5s timeout that never hangs non-interactive shells.
7. **Persistent State Independence**: Hardware baselines and preferences reside at `/data/adb/pacman-powerguard/` outside `$MODDIR`, ensuring module updates or reinstalls never wipe stock baselines.
8. **Universal Multi-Zone Thermal Hysteresis**: Thermal guard (Battery >= 43.0°C / SoC >= 70.0°C) and automated charge bypass run in ALL modes, and automatically clear bypass on startup.
9. **Zero Dynamic Swapoff**: Memory topology remains static during profile switching, preserving the `/dev/block/loop44` writeback device and eliminating OOM freeze vectors.

## Components & Lifecycle

```
KSU install      customize.sh        perms, default profile=auto, sets 0755 bin/pg_ctl
boot (early)     post-fs-data.sh     save_orig_hw FIRST → apply_io(512) + apply_vm
                                     (no settings calls: system_server not running)
boot (late)      service.sh          wait sys.boot_completed → save_orig_settings
                                     → apply active profile → spawn daemon.sh (nohup)
daemon launcher  daemon.sh           exec "$BIN" daemon "$MODDIR" (hands off to pure C)
core daemon      bin/pg_ctl          Native C Bionic ELF:
                                     - 50ns screen probe via debug.tracing.screen_state + backlight fallback
                                     - Sub-40µs sysfs mutations with WriteCache
                                     - Multi-zone thermal hysteresis + charge bypass
                                     - Smart 80% battery protection + full-cycle override
user / action    action.sh           exec "$BIN" action (interactive cockpit & menu)
uninstall        uninstall.sh        kill daemon PID → deferred restore_settings on boot → rm state
common.sh        common.sh           core logic + cached settings writes + fallback handlers
persistent state /data/adb/pacman-powerguard: profile, orig.conf, doze.orig, charge.conf, charge_full
```

## Auto Mode State Machine (pg_ctl daemon)

```
priority:  thermal guard: trip (batt >= 430 | soc >= 70000) → battery (holds until batt <= 395 & soc <= 56000)
           charge limit: cap >= 80% & plugged               → bypass (holds until cap <= 75%, bypassed by full-charge)
           usb/online == 1                                  → performance (uncapped burst)
           is_screen_awake() == 0                           → sleep (1.2GHz / 1.4GHz caps, cpuset 0-1, 692MHz GPU)
           otherwise                                        → balanced (full 2.0/2.8GHz headroom, 1ms sugov, 905MHz GPU)
manual:    profile != "auto" → daemon profile mutations stand down (thermal guard & charge limits remain active)
drift:     every 300th tick (600s) heals hardware profile idempotently through WriteCache
```
