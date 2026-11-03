# ARCHITECTURE — PowerGuard Core (v1.4) & HAMA Local AI Architecture

Device binding: Nothing Phone 2a `Pacman`/A142 · MT6886 Dimensity 7200 Pro ·
Android 16 (SDK 36) · KernelSU (uid 0, `u:r:ksu:s0`) · A/B slot `_a` ·
bootloader unlocked (vboot orange).

## Design Principles
1. **Hybrid Architecture**: Native C binary (`bin/pg_ctl`) for sub-microsecond atomic sysfs mutations + shell wrappers for standard KernelSU module hooks.
2. **Separated Snapshot Lifecycle**: Hardware sysfs snapshots occur in `post-fs-data.sh`; framework settings snapshots occur strictly after `sys.boot_completed=1` in `service.sh`.
3. **Zero Dynamic Swapoff**: Memory topology remains static during profile switching, preserving the `/dev/block/loop44` writeback device and eliminating OOM freeze vectors.
4. **Thermal Hysteresis & Fast Wake**: 410 deci-°C trip / 390 deci-°C clear prevents 30s thermal oscillation; 3s sub-ticks provide instant wake-up responsiveness.
5. **Heterogeneous AI Orchestration (HAMA-Eco)**: Dedicated runner (`ai_runner.py`) utilizing 2x Cortex-A715 cores (`taskset -c 6,7`), GPU Mali-G610 MC4 offloading, and closed-loop thermal regulation (<40°C chassis temperature).

## Components & Lifecycle

```
KSU install      customize.sh        perms, default profile=auto, sets 0755 bin/pg_ctl
boot (early)     post-fs-data.sh     save_orig_hw FIRST → apply_io(512) + apply_vm
                                     (no settings calls: system_server not running)
boot (late)      service.sh          wait sys.boot_completed → save_orig_settings
                                     → apply active profile → spawn daemon.sh (nohup)
background       daemon.sh           profile=="auto": 3s wake check, thermal hysteresis
                                     (trip 410 / clear 390), 600s drift re-assert
user             action.sh           cycle: battery → balanced → performance → auto → battery
uninstall        uninstall.sh        kill daemon PID → restore_all → rm logs/pid
core engine      bin/pg_ctl          Native C Bionic ELF: atomic I/O, snapshot, poll
ai runner        scripts/ai_runner.py Battery-saving local model runner with HAMA-Eco
```

## Auto Mode State Machine (daemon.sh)

```
priority:  thermal guard: trip >= 410 (41.0°C) → battery (holds until <= 390)
           usb/online == 1                      → performance
           mWakefulness != Awake                → battery
           otherwise                            → balanced
manual:    profile != "auto" → daemon stands down (LAST reset, no mutations)
re-assert: every 200th tick (600s) re-runs do_apply(LAST) — counters perfserv/GMS drift
```
