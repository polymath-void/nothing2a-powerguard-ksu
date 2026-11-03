# PowerGuard — Module Architecture & Anti-Hallucination Rules (v1.4)

> Device: Nothing Phone 2a (Pacman / A142), Dimensity 7200 Pro (MT6886),
> Android 16 (SDK 36), KernelSU, bootloader unlocked, A/B slot _a.

## Rules (binding for any future edit of this module)

1. **No unverified sysfs.** Every path written by a script MUST appear in the
   Verified Interface Table below, with its live-observed value.
2. **No guessed settings keys.** Every `settings`/`device_config` key MUST be
   confirmed on-device before use.
3. **Guarded writes only.** All sysfs writes go through `pg_ctl w` or `w()` (existence +
   writability check). A missing node is a no-op, never a bootloop vector.
4. **Separated snapshot lifecycle.** Hardware sysfs snapshots (`save_orig_hw`) occur
   during `post-fs-data`. Android framework settings (`save_orig_settings`) occur
   strictly after `sys.boot_completed=1`.
5. **No dynamic swapoff in loops.** zRAM geometry must NOT be mutated dynamically inside
   runtime daemon loops. Memory topology remains static during profile switches.
6. **Syntax & Selftest gate before packaging:** `sh -n` every script, verify `_selftest.sh` exits 0, then zip.

## Verified Interface Table (live-probed, root)

| Path / Key | Stock value | Verified writable | Used by |
|---|---|---|---|
| `policy{0,6}/sugov_ext/up_rate_limit_us` | 1000 | YES (1000→20000→1000) | apply_cpu |
| `policy{0,6}/sugov_ext/down_rate_limit_us` | 1000 | YES | apply_cpu |
| `/sys/module/ged/parameters/gpu_cust_upbound_freq` | 1010000 | YES (→692000/700000/905000) | gpu_cap |
| GPU OPP table (`/proc/gpufreqv2/gpu_working_opp_table`) | 37 OPPs, 1010000..360000 | read-only | 692000 (324mW), 905000 (531mW), 1010000 (645mW) |
| `/sys/block/sd{a,b,c}/queue/read_ahead_kb` | 1024/1024/512 | YES | apply_io |
| `/proc/sys/vm/dirty_expire_centisecs` | 3000 | YES | apply_vm |
| `/proc/sys/vm/dirty_writeback_centisecs` | 300 | YES | apply_vm |
| `/proc/sys/vm/dirty_ratio` | 20 | YES | apply_vm |
| `/proc/sys/vm/swappiness` | 100 | YES | apply_vm |
| `device_config put device_idle <key>` | n/a (A14+ namespace) | YES (put/get/delete tested) | doze_aggressive |
| `settings system screen_off_timeout` | 600000 | YES | battery/perf profiles |
| `settings system peak_refresh_rate` | 120.1 | YES | battery/perf profiles |
| `settings system screen_brightness_mode` | 0 | YES | battery profile |
| `settings global ble_scan_always_enabled` | 0 | YES | battery profile |
| `settings global wifi_scan_always_enabled` | 1 | YES | battery profile |
| `settings global transition_animation_scale` | 1.0 | YES | apply_anim |
| `settings global window_animation_scale` | 1.0 | YES | apply_anim |
| `settings global animator_duration_scale` | 1.0 | YES | apply_anim |
| `/sys/class/power_supply/battery/temp` | 380 (deci-C = 38.0°C) | read-only | daemon thermal guard (trip 410, clear 390) |
| `/sys/class/power_supply/usb/online` | 0 (exists; `ac/online` does NOT) | read-only | daemon charging detect |
| `dumpsys power` → `mWakefulness=` | Awake | read-only | daemon screen state |

## Components (v1.4)

```
module.prop         metadata (v1.4)
bin/pg_ctl          Native C engine (Bionic ELF): sub-microsecond atomic sysfs I/O
src/pg_ctl.c        Source code for native C engine
customize.sh        install: perms, sets 0755 on bin/pg_ctl, default profile=auto
post-fs-data.sh     early: save_orig_hw FIRST -> apply_io(512) + apply_vm
service.sh          late_start: wait boot -> save_orig_settings -> apply active -> spawn daemon
daemon.sh           auto mode: 3s wake check, thermal hysteresis (410/390), 600s drift re-assert
action.sh           KSU button: battery -> balanced -> performance -> auto -> battery
uninstall.sh        kills daemon PID -> restore_all -> cleanup
common.sh           core logic + fallback shell handlers
profile             persisted selection: battery|balanced|performance|auto|ai
```

## Profile Matrix (v1.4)

| Tunable | battery | balanced | performance | ai (HAMA-Eco) | stock (uninstall) |
|---|---|---|---|---|---|
| sugov_ext up/down rate (µs) | 20000 / 500 | 5000 / 5000 | 500 / 20000 | 0 / 10000 | 1000 / 1000 (snapshot) |
| GPU upbound (kHz) | 700000 | 905000 | 1010000 | 1010000 (eco: 692000) | 1010000 |
| read_ahead_kb | 512 | 1024 | 1024 | 2048 | 1024/1024/512 (snapshot) |
| dirty expire/writeback | 6000 / 3000 | 3000 / 300 | 2000 / 1000 | 3000 / 300 | 3000 / 300 |
| dirty_ratio / swappiness | 25 / 100 | 20 / 100 | 30 / 120 | 20 / 10 | 20 / 100 |
| zRAM | static boot | static boot | static boot | static boot | stock |
| peak refresh / timeout | 60Hz / 30s | stock / stock | 120.1Hz / 120s | stock / stock | snapshot restore |
| animation scales | 0.5 | 0.5 | 0.35 | 0.5 | snapshot restore |
| doze (device_config) | aggressive | restore | restore | restore | restore |
