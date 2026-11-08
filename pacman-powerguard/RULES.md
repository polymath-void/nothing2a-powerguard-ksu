# PowerGuard — Module Rules & Verified Interface (v2.4)

> Device: Nothing Phone 2a (Pacman / A142), Dimensity 7200 Pro (MT6886),
> Android 16 (SDK 36), kernel `5.15.189-android13-8`, KernelSU, A/B slot `_a`.

## Binding rules

1. **No unverified sysfs.** Every path a script writes MUST appear in the Verified Interface
   Table below with its live-observed value and unit.
2. **No guessed settings keys.** Every `settings` / `device_config` key MUST be confirmed
   on-device before use.
3. **Guarded writes only.** All sysfs writes go through `write_if_diff()` (or `w()` in the
   shell fallback). A missing node is a no-op, never a bootloop vector.
4. **Verified safety writes.** `battery/disable` is written only through
   `apply_charge_bypass()`, which confirms the value by readback. Never log "engaged"/
   "released" for an unverified write.
5. **State-scoped control.** `sugov_ext/*` and `/dev/cpuset/*` are written ONLY while in the
   throttling profiles (`sleep`, `battery`) where they provably hold (measured ≥30 s asleep).
   Leaving a throttling profile releases them **once** via `release_contested()`; they are
   never re-asserted while awake (measured: reverted ≤4 s / ≤2 s).
6. **Cap semantics.** `scaling_max_freq` is a *cap*: the assertion is `live <= want`, because
   the kernel OPP clamp legitimately lowers it. Do not report a clamp as drift.
7. **No unmeasured claims.** No doc, log line, `ui_print` or `module.prop` description may
   state a performance number that has not been measured on the device with a reproducible
   command. (v2.3.1 removed "< 40 μs" and "1 ms surge".)
8. **Shutdown contract.** Any code that can set `battery/disable=1` must guarantee release on
   `SIGTERM/SIGINT/SIGHUP` and on daemon start.
9. **Baseline capture window.** The hardware baseline is captured before any PowerGuard
   mutation (post-fs-data or `service.sh` before `do_apply`). It is atomic
   (`tmp+fsync+rename`) and refused if it already contains PowerGuard's own sugov values.
   Cpuset values are NOT evidence of poisoning — the platform itself alternates 0-2/0-3.
10. **Doze is verified, never cached blindly.** 12×5 s retry, `device_config get` comparison,
    cache scoped to `boot_id`, failure surfaced as `doze=off`.
11. **No dynamic memory mutation.** No `swapoff`, no zRAM resize inside runtime loops.
12. **Brightness sovereignty (HARD).** Never write `screen_brightness_mode`.
13. **Zero Java VM spawns in transitions.** Screen lock/unlock and thermal/charge changes must
    only perform sysfs/procfs I/O in the C daemon.
14. **Persistent state outside `$MODDIR`** at `/data/adb/pacman-powerguard/`.
15. **Uninstall must be verified.** Retry the framework restore (5×10 s with `settings get`
    comparison) and delete the state directory only after verification; otherwise keep it.
16. **No unenforceable promise.** The charge limit is ADVISORY on firmware where the actuator is
    unverified; the daemon must report `actuator=verified|INEFFECTIVE` and never claim protection.
17. **Plausible SoC only.** Never act on a capacity that contradicts the pack voltage
    (`cap_voltage_consistent`). A divergence is logged once and keeps charge limits advisory.
    Never autonomously write to `battery/reset` during background monitoring (D-56); manual
    re-initialisation is strictly reserved for `pg_ctl soc_fix`.
18. **Gates before packaging:** `clang -Werror` clean, `sh -n` on every script, python suite
    green, and `tests/test_charge_machine.c` green (`scripts/build.sh` enforces all four).

## Verified Interface Table (live-probed, root, 2026-11-08)

| Path / Key | Stock value | Writable | Notes |
|---|---|---|---|
| `policy{0,6}/sugov_ext/up_rate_limit_us` | `1000` | YES | **contested while awake** (reverted ≤4 s); holds ≥30 s asleep |
| `policy{0,6}/sugov_ext/down_rate_limit_us` | `1000` | YES | same |
| `policy0/scaling_max_freq` | `2000000` (clamped to 1.2–1.7 GHz by thermal budget) | YES | cap only; `live <= want` is the correct assertion |
| `policy6/scaling_max_freq` | `2800000` (clamped 1.4–2.2 GHz) | YES | same |
| `/dev/cpuset/background/cpus` | `0-3` (platform also writes `0-2` itself) | YES | **contested**: `system_server` re-asserts ≤2 s while awake |
| `/dev/cpuset/system-background/cpus` | `0-3` | YES | same |
| `/sys/module/ged/parameters/gpu_cust_upbound_freq` | `1010000` | YES | holds ≥30 s; platform may restore `1010000` over minutes → healed on the 10-min pass |
| `/sys/class/power_supply/battery/disable` | `0` | YES | `1` = charging disabled; verified by readback |
| `/sys/class/power_supply/battery/temp` | `deci-°C` (`390` = 39.0 °C) | read-only | unit trap — do not treat as milli-°C |
| `/sys/class/power_supply/battery/status` | `Charging`/`Discharging`/`Not charging`/`Full` | read-only | used for the override `Full` termination |
| `/sys/class/power_supply/usb/online` | `0`/`1` | read-only | the only charger node on this device |
| `/sys/class/thermal/thermal_zone0/temp` | `soc_max`, milli-°C | read-only | SoC die |
| `/sys/block/sd{a,b,c}/queue/read_ahead_kb` | `1024/1024/1024` | YES | the v2.1 note claiming `512` for `sdc` was wrong |
| `/proc/sys/vm/{dirty_expire_centisecs,dirty_writeback_centisecs,dirty_ratio,swappiness}` | `3000/500/20/60` | YES | holds |
| `debug.tracing.screen_state` | `2` awake, `1/3/4` off/doze | read-only (root) | **transient**; unprivileged readers get nothing → fallback chain required |
| `/sys/class/leds/lcd-backlight/brightness` | `>0` awake | read-only | fallback 1 |
| `/sys/class/drm/card0-DSI-1/dpms` | `On`/`Off` | read-only | fallback 2 |
| `device_config device_idle <key>` | `null` (unset) | YES when applied after boot settles | 11 keys; verified apply, retried |
| `settings system screen_off_timeout` / `peak_refresh_rate` | `600000` / `120.1` | YES | written only in throttling/manual profiles |

## Profile matrix (v2.3.1)

| Tunable | sleep | battery | balanced | performance |
|---|---|---|---|---|
| sugov up/down (μs) | 25000/500 *(managed)* | 20000/500 *(managed)* | **not managed** | **not managed** |
| CPU max little/big (kHz) | 1200000/1400000 | 1400000/1800000 | 2000000/2800000 (release; kernel clamps) | same |
| cpuset background/sys-bg | 0-1 / 0-2 *(managed)* | 0-1 / 0-2 *(managed)* | **not managed** | **not managed** |
| GPU upbound (kHz) | 692000 | 700000 | 905000 | 1010000 |
| read_ahead_kb | 256 | 512 | 1024 | 1024 |
| dirty expire/writeback | 6000/3000 | 6000/3000 | 3000/1500 | 2000/1000 |
| dirty_ratio / swappiness | 25/100 | 25/100 | 20/100 | 30/100 |
| screen_brightness_mode | UNTOUCHED | UNTOUCHED | UNTOUCHED | UNTOUCHED |

Node counts: **16** for sleep/battery, **10** for balanced/performance.

## Recovery

```sh
pg_ctl charge_bypass 0        # release a stranded charge bypass
pg_ctl limit on               # restore the 80/75 limit
pg_ctl release                # restore sugov + cpuset to baseline values
pg_ctl apply_hw balanced      # re-apply the caps-only profile
```
