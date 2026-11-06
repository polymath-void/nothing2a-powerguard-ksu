# PowerGuard — Module Architecture & Anti-Hallucination Rules (v2.0)

> Device: Nothing Phone 2a (Pacman / A142), Dimensity 7200 Pro (MT6886),
> Android 16 (SDK 36), KernelSU, bootloader unlocked, A/B slot _a.

## Rules (binding for any future edit of this module)

1. **No unverified sysfs.** Every path written by a script MUST appear in the
   Verified Interface Table below, with its live-observed value.
2. **No guessed settings keys.** Every `settings`/`device_config` key MUST be
   confirmed on-device before use.
3. **Guarded writes only.** All sysfs writes go through `pg_ctl w`, `write_if_diff()`, or `w()`
   (existence + writability check). A missing node is a no-op, never a bootloop vector.
4. **Separated snapshot lifecycle.** Hardware sysfs snapshots (`save_orig_hw`) occur
   during `post-fs-data`. Android framework settings (`save_orig_settings`) occur
   strictly after `sys.boot_completed=1`.
5. **No dynamic swapoff in loops.** zRAM geometry must NOT be mutated dynamically inside
   runtime daemon loops. Memory topology remains static during profile switches.
6. **Screen Brightness Mode Sovereignty (HARD RULE).** PowerGuard must NEVER write to
   `screen_brightness_mode`. Adaptive brightness is a user preference and Android sensor loop;
   clobbering it resets `DisplayPowerController` ambient lux learning curves.
7. **Kernel OPP Clamping & WriteCache Safety.** Never repeatedly write to sysfs nodes whose
   read-back value is clamped by kernel hardware OPP tables (e.g. `scaling_max_freq` on MT6886).
   All sysfs writes in `pg_ctl` must pass through `WriteCache` to eliminate redundant sysfs write interrupts.
8. **Snapshot Idempotency & Factory Baseline.** Hardware snapshot (`save_orig_hw`) must gate
   against duplicate appends (`cpu_up=` presence check). Factory baselines (`cpu_max_p0=2000000`,
   `cpu_max_p6=2800000`, `cpuset_bg=0-3`) must be protected from being corrupted by active battery profiles.
9. **Zero Java VM Spawns in Active Transitions.** The auto daemon loop must run in pure
   compiled C (`pg_ctl daemon`). Screen lock/unlock transitions must ONLY execute sub-40µs kernel sysfs
   writes, completely eliminating ART Java VM (`app_process`) CLI invocations (`settings put`, `device_config put`).
10. **Syntax & Selftest gate before packaging:** `sh -n` every script, verify `_selftest.sh` exits 0, then zip.
11. **WriteCache Drift vs Clamp Invariant.** WriteCache must record the read-back value after write. Nodes holding that read-back are kernel OPP clamps and skipped; nodes altered by external services (PowerHAL) are classified as drift and re-asserted.
12. **Universal Thermal Safety & Startup Reset.** Thermal throttle and charge bypass logic MUST evaluate across all modes (not just auto). `battery/disable` must reset to `0` on daemon boot to avoid stranding charge bypass.
13. **Persistent State Outside Module Dir.** Original snapshots (`orig.conf`, `doze.orig`) and settings must be stored in `/data/adb/pacman-powerguard/` so module reinstallation/update never wipes the stock baseline.

## Verified Interface Table (live-probed, root)

| Path / Key | Stock value | Verified writable | Used by |
|---|---|---|---|
| `policy{0,6}/sugov_ext/up_rate_limit_us` | 1000 | YES (1000→20000→1000) | apply_cpu (1ms instant response in balanced) |
| `policy{0,6}/sugov_ext/down_rate_limit_us` | 1000 | YES | apply_cpu |
| `policy0/scaling_max_freq` | 2000000 (OPP clips to 1900000) | YES | apply_cpu_caps (sleep: 1200000, batt: 1400000) |
| `policy6/scaling_max_freq` | 2800000 (OPP clips to 2300000) | YES | apply_cpu_caps (sleep: 1400000, batt: 1800000) |
| `/dev/cpuset/background/cpus` | 0-3 | YES | apply_cpusets (sleep: 0-1, balanced: 0-2) |
| `/dev/cpuset/system-background/cpus` | 0-5 | YES | apply_cpusets (sleep: 0-2, balanced: 0-3) |
| `/sys/module/ged/parameters/gpu_cust_upbound_freq` | 1010000 | YES (→692000/700000/905000) | gpu_cap |
| `/sys/class/power_supply/battery/disable` | 0 | YES (0=charge, 1=bypass) | charge_bypass (thermal safety) |
| `/sys/block/sd{a,b,c}/queue/read_ahead_kb` | 1024/1024/512 | YES | apply_io |
| `/proc/sys/vm/dirty_expire_centisecs` | 3000 | YES | apply_vm |
| `/proc/sys/vm/dirty_writeback_centisecs` | 300 | YES | apply_vm |
| `/proc/sys/vm/dirty_ratio` | 20 | YES | apply_vm |
| `/proc/sys/vm/swappiness` | 100 | YES | apply_vm |
| `device_config put device_idle <key>` | n/a (A14+ namespace) | YES (boot-only application) | doze_aggressive |
| `settings system screen_off_timeout` | 600000 | YES (manual battery only) | user-preference preserved in auto |
| `settings system peak_refresh_rate` | 120.1 | YES (manual battery only) | 120Hz LTPO preserved in auto |
| `/sys/class/leds/lcd-backlight/brightness` | >0 (Awake) / 0 (Asleep) | read-only | fast 2µs screen state probe |
| `/sys/class/drm/card0-DSI-1/dpms` | On / Off | read-only | secondary display fallback |
| `/sys/class/thermal/thermal_zone0/temp` | milli-°C (soc_max) | read-only | daemon multi-zone thermal guard |
| `/sys/class/power_supply/battery/temp` | deci-°C (380 = 38.0°C) | read-only | daemon battery thermal guard |
| `/sys/class/power_supply/usb/online` | 0 / 1 | read-only | daemon AC charging detect |

## Components (v2.0)

```
module.prop         metadata (v2.0, versionCode 200)
bin/pg_ctl          Native C engine: sub-40µs direct kernel sysfs I/O + WriteCache + Pure C Daemon
src/pg_ctl.c        Source code for native C engine
customize.sh        install: perms, sets 0755 on bin/pg_ctl, default profile=auto
post-fs-data.sh     early: save_orig_hw FIRST → apply_io(512) + apply_vm
service.sh          late_start: wait boot → save_orig_settings → apply active → spawn daemon.sh
daemon.sh           launcher: hands off via exec to bin/pg_ctl daemon
action.sh           KSU button: battery -> balanced -> performance -> auto -> battery
uninstall.sh        kills daemon PID → restore_all → rm logs/pid
common.sh           core logic + cached settings writes + fallback shell handlers
profile             persisted selection: battery|balanced|performance|auto
```

## Profile Matrix (v2.0)

| Tunable | sleep (auto) | battery (manual) | balanced (active) | performance (boost) | stock (uninstall) |
|---|---|---|---|---|---|
| Little / Big CPU max (kHz) | 1200000 / 1400000 | 1400000 / 1800000 | 2000000 / 2800000 (full) | 2000000 / 2800000 (uncapped) | factory (2000000 / 2800000) |
| sugov_ext up/down rate (µs) | 25000 / 500 | 20000 / 500 | 1000 / 4000 (1ms surge) | 500 / 20000 (max hold) | 1000 / 1000 |
| Background cpuset | 0-1 | 0-1 | 0-2 (Little cores only) | 0-3 | 0-3 (factory) |
| GPU upbound (kHz) | 692000 | 700000 | 905000 | 1010000 | 1010000 |
| Screen brightness mode | UNTOUCHED | UNTOUCHED | UNTOUCHED | UNTOUCHED | UNTOUCHED |
| Screen refresh rate | native | 60Hz | 120.1Hz (LTPO) | 120.1Hz | snapshot restore |
| read_ahead_kb | 256 | 512 | 1024 | 1024 | 1024/1024/512 |
| dirty expire / writeback | 6000 / 3000 | 6000 / 3000 | 3000 / 1500 | 2000 / 1000 | 3000 / 300 |
| dirty_ratio / swappiness | 25 / 100 | 25 / 100 | 20 / 100 | 30 / 100 | 20 / 100 |
| zRAM | static boot | static boot | static boot | static boot | stock |
| doze (device_config) | aggressive | aggressive | boot-persisted | restore | restore |
