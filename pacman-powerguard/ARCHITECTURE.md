# ARCHITECTURE — PowerGuard (v2.4)

Device binding: Nothing Phone 2a `Pacman`/A142 · MT6886 Dimensity 7200 Pro ·
Android 16 (SDK 36) · kernel `5.15.189-android13-8` · KernelSU (uid 0, `u:r:ksu:s0`) ·
A/B slot `_a` · bootloader unlocked.

> Every performance number in this document is **measured on the device** (root) and is
> reproducible with the command shown. Numbers without a command behind them were removed
> in v2.3.1 — the previous revision claimed "< 40 μs transitions" and "1 ms surge", both of
> which were 800× off and unmeasurable respectively.

## Measured facts this design is built on

| Fact | Value | How measured |
|---|---|---|
| Screen-state property `debug.tracing.screen_state` | `2` when awake; **absent between transitions** | `getprop` (root). Unprivileged readers see nothing → the fallback chain is mandatory |
| SoC die sensor | `thermal_zone0` = `soc_max`, milli-°C | `cat /sys/class/thermal/thermal_zone0/{type,temp}` |
| Battery temperature unit | **deci-°C** (`390` = 39.0 °C) | `cat /sys/class/power_supply/battery/temp` |
| Charger node | `usb/online` only (no `ac`, no `dc` on this device) | `ls /sys/class/power_supply/` |
| CPU cap ceiling | kernel clamps writes to 1.2–1.7 GHz (little) / 1.4–2.2 GHz (big), varying with thermal budget | write `2000000` → read back a lower value |
| Contested nodes (awake) | `sugov_ext/*` reverted ≤4 s, `/dev/cpuset/*` ≤2 s by vendor perf HAL / `system_server` | 30 s sampling at 2 s |
| Contested nodes (asleep) | both families **hold ≥30 s** | 30 s sampling, screen off |
| Transition cost | `apply_hw` = **32.4 ms** end-to-end (16 nodes, no ART VM) | `time pg_ctl apply_hw balanced` |
| Daemon cost | **0.3 % of one core**, RSS 2.8 MB | `/proc/<pid>/stat` delta over 10 s |
| `device_config` writes | work when applied after `system_server` settles; fail silently 3 s after boot | `put`/`get`/`delete` on `device_idle` |

## Design principles

1. **Pure native C daemon.** The runtime loop is self-contained C: wake/sleep, thermal,
   charge policy. No `settings`/`device_config`/`app_process` on any transition — measured
   0.3 % of one core and 2.8 MB RSS.
2. **State-scoped control (v2.3).** Nodes owned by the vendor (sugov rate limits) or by
   `system_server` (cpusets) are written **only in the throttling profiles** (`sleep`,
   `battery`) where they provably hold, and are **released once** on exit to `balanced`/
   `performance` using the values captured in the baseline. They are never re-asserted while
   awake — that was the v2.1 write-fight.
3. **Cap-aware verification.** For `scaling_max_freq` the assertion is "cap honored"
   (`live <= want`), because the kernel OPP clamp legitimately lowers it. Everything else
   requires exact equality. There is no permanent false `DIFF`.
4. **Verified writes.** `write_if_diff()` returns applied/failed/skipped, and
   `apply_charge_bypass()` confirms by readback. The daemon never logs "engaged"/"released"
   for a write it did not observe landing.
5. **Shutdown contract.** `SIGTERM|SIGINT|SIGHUP` release `battery/disable` (verified),
   unlink the pidfile and log. Verified: hold → `kill -TERM` → `disable=0`.
6. **Baseline integrity.** The hardware baseline is captured atomically, only during the
   window before PowerGuard mutates anything, and is refused when it already contains
   PowerGuard's own sugov values (the only unambiguous poison signal — the platform itself
   alternates `cpuset` between `0-2` and `0-3`). An incomplete or poisoned file arms a
   re-capture on the next clean boot.
7. **Doze with verification.** `device_idle` keys are applied, read back, retried 12×5 s and
   cached only on success, scoped to the current `boot_id`. Result is surfaced as `doze=` in
   `pg_ctl status`.
8. **Display sovereignty.** `screen_brightness_mode` is never written. Adaptive brightness is
   the user's.
9. **AOD-aware wake detection.** `debug.tracing.screen_state`: `STATE_ON (2)` = interactive;
   `STATE_DOZE (3)` / `STATE_DOZE_SUSPEND (4)` / `STATE_OFF (1)` = sleep. The property is
   transient, so backlight → DPMS fallbacks follow, and the chosen source is reported as
   `src=` in `status`.
10. **Universal thermal guard.** Battery ≥ 43.0 °C or SoC ≥ 70.0 °C trips (clear at
   39.5 / 56.0 °C), evaluated in **every** mode; charge bypass is released on clear and on
    daemon start.
11. **No dynamic memory mutation.** No `swapoff`, no zRAM resizing in any loop.
12. **Persistent state outside `$MODDIR`** at `/data/adb/pacman-powerguard/`, so a module
    update cannot wipe the baseline.

## Charge policy — ADVISORY (v2.6)

**Measured on this firmware: the charge limit cannot be enforced.**
- `battery/disable=1` is accepted but charging continued at 0.9–1.4 A for 45 s.
- `primary_chg/input_current_limit=100` is accepted but the current did not change for 30 s.
- `aw32280-standalone/*` and `/sys/devices/platform/charger/{Charging_mode,High_voltage_chg_enable,
  Thermal_throttle}` are not writable even as root (USB-PD PPS path).

Therefore the state machine below runs, but its effect is **verified at runtime** (after 5 ticks in
HOLD the daemon checks `status`/`current_now`) and reported honestly:

```
actuator=verified | INEFFECTIVE   (in `pg_ctl status`)
note: charge limit is advisory on this firmware
```

The 80 % limit is *advisory*: the module will not claim protection it cannot prove. Restore/telemetry
(`charge.conf`, override flag, thermal bypass state) stay intact so the feature works the moment a
firmware exposes a real actuator.

## Charge policy state machine

```
IDLE            charging allowed (or discharged below resume)
HOLD            limit reached while plugged: battery/disable=1 until cap <= resume
FULL_OVERRIDE   one-shot 100 % charge: bypass released, ends on
                cap>=99 | status=Full | 6 h age | 3 unplugged ticks | discharged to resume
THERMAL_BYPASS  guard tripped while plugged (outranks the other two)

INVARIANT (asserted after every verified write):
    battery/disable == 1   <=>   state in {HOLD, THERMAL_BYPASS}
```

`charge_decide()` and `override_expiry_reason()` are pure functions with no filesystem or
global state, covered by `tests/test_charge_machine.c` — 472 checks including 429 combinations
proving an unplugged device never enters HOLD or THERMAL_BYPASS.

The gauge itself is cross-checked: `cap_voltage_consistent()` rejects a capacity that contradicts
the pack voltage (measured failure: `capacity=50` at 4251 mV while the kernel computed `soc:88.18`).
When that happens the daemon logs it once and keeps the limit inactive. Zero autonomous writes to
`battery/reset` are performed in background to prevent corrupting the fuel gauge during discharge (D-56).
`pg_ctl soc_fix` exposes manual gauge re-initialisation on demand.

## Components & lifecycle

```
KSU install      customize.sh        perms, default profile=auto, 0755 bin/pg_ctl
boot (early)     post-fs-data.sh     save_orig_hw first; io/vm applied ONLY once a validated
                                     baseline exists (never mutate before capture)
boot (late)      service.sh          wait sys.boot_completed → save_orig_hw (retry) →
                                     save_orig_settings → spawn daemon → apply profile
                                     (daemon first so a 60 s doze retry cannot delay the loop)
daemon launcher  daemon.sh           exec bin/pg_ctl daemon "$MODDIR"
core daemon      bin/pg_ctl daemon   screen probe → thermal → charge state machine →
                                     state-scoped profile apply → publish status
user / action    action.sh           exec bin/pg_ctl action (cockpit, 3.5 s stdin timeout)
uninstall        uninstall.sh        stop daemon → verified restore (5×10 s) → delete state
                                     only after verification
common.sh        common.sh           framework keys, doze (verified), baseline, fallbacks
```

## Auto-mode state machine

```
priority:  thermal trip (batt>=430 | soc>=70000) → battery  [holds until batt<=395 & soc<=56000]
           screen off/AOD                        → sleep     [1200000/1400000, cpuset 0-1/0-2]
           usb/online == 1                       → performance
           otherwise                              → balanced
manual:    profile != "auto" → daemon stops driving profiles; thermal + charge still active
heal:      every 300 ticks (~10 min) re-assert caps/GPU only — contested nodes are never
           re-asserted while awake
release:   on entering a caps-only profile from a throttling one, the 6 contested nodes are
           restored once from the baseline (poisoned values sanitized)
```

## Node contract

`build_nodes()` emits **16** nodes for `sleep`/`battery` and **10** for
`balanced`/`performance` (fast sets 9 / 3): sugov rate limits ×4 and cpusets ×2 exist only in
the throttling profiles; CPU caps ×2, GPU ×1, read-ahead ×3 and VM ×4 exist in all.
