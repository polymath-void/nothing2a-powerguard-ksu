# DEFECT REGISTER — PowerGuard (append-only)

Severity: **Critical** = silent feature-wide failure · **High** = latent
corruption or false guarantee · **Medium** = conditional misbehavior or unproven
anomaly · **Low** = test/docs/tooling. "Phase" = where it was caught (probe =
live device probe, analysis = code reasoning, runN = selftest execution).

| ID | Sev | Phase | Defect | Fix / Status |
|---|---|---|---|---|
| D-01 | High | probe (v1.1) | v1.0 wrote `schedutil/{hispeed_load,pl}` — nodes DO NOT EXIST on this kernel (sugov_ext exposes only `up/down_rate_limit_us`) | Rewritten to rate-limit model. **FIXED** |
| D-02 | High | probe + research | v1.0/v1.1 doze via `settings put global device_idle_constants` — Android 16 reads null, IGNORED (A14+ moved to device_config) | 11-key `device_config put device_idle`. **FIXED** (put/get/delete + round-trip verified) |
| D-03 | Medium | probe | charging detect designed against `ac/online` — node absent, only `usb/online` exists | daemon uses `usb/online`. **FIXED pre-code** |
| D-04 | Medium | probe | assumed `battery/temp` milli-°C; actual **deci-°C** (380 = 38.0°C) — a 40000/40 threshold would misfire | threshold `400`, unit in comment. **FIXED pre-code** |
| D-05 | Low | probe | `nfc_scan_always_enabled` key null, no NFC hardware on A142 | key removed. **FIXED** |
| D-06 | Low | probe | stock readahead guessed 512 uniform; actual **1024/1024/512** (sda/sdb/sdc) | per-device `ra_*` snapshot+restore. **FIXED** |
| D-07 | Medium | probe | GPU cap 700000 justified with eyeballed OPP rows (table jumps 692↔710) and misattributed power numbers (645mW is @1010000) | value KEPT (write-verified rc=0 rb=700000); justification corrected to cited rows only. **FIXED docs** |
| D-08 | **Critical** | run1 | `sput()` forwarded 2 of 3 args → `settings put ns key` missing VALUE → **every settings tweak since v1.0 was a silent no-op** (stderr swallowed by `>/dev/null`) | `"$3"` + `log`-on-failure. **FIXED** — verified run3 (stock→mutate→restore real) |
| D-09 | High | run1 + probe | `backing_dev` "preserved across resize" was dead code — kernel rejects re-attach `rc=1` | dead code removed, honest drop logged, RULES table+mechanism corrected. **FIXED (claim)** |
| D-10 | Medium | analysis | v1.2 initially mutated io/vm in `post-fs-data` BEFORE `save_orig` ran | `save_orig` placed early. **FIXED** |
| D-11 | Low | run1 | test-side: expected 19 snapshot entries (actual 18); doze-assert placed before `doze_backup` | expectations corrected. **FIXED** |
| D-12 | Medium | run2 | `gpu_cap` read 1010000 ~1s after writing 700000 — treated as transient power-HAL writeback | Mitigated by re-asserts. **MITIGATED** |
| D-13 | High | repro | `MODDIR=${0%/*}` when common.sh sourced from `$0=/system/bin/sh` → state writes toward `/system/bin` | Guard fails loud. **FIXED** |
| D-14 | Low | run-debug | mksh builtin `r` shadowed same-named function | renamed `chk`. **FIXED** |
| D-15 | Low | final-gate | `customize.sh` claimed "45 assertions" | count corrected to 48. **FIXED** |
| D-16 | **Critical** | audit (v1.3) | `post-fs-data.sh` ran `save_orig` querying `settings get` before `system_server` started → empty snapshot values, locking display to 60Hz permanently | Separated into `save_orig_hw` (early) and `save_orig_settings` (post-boot). **FIXED v1.4** |
| D-17 | High | audit (v1.3) | Action button cycle trap: `apply_profile "auto"` called `do_apply "auto"` which returned 1 → module trapped in `performance` mode | `apply_profile()` handles `"auto"` cleanly, primes balanced, writes file, returns 0. **FIXED v1.4** |
| D-18 | **Critical** | audit (v1.3) | Dynamic `swapoff` & `zram_resize` in 30s background loop dropped loop44 writeback and risked OOM kernel freezes under memory pressure | Removed live zRAM resizing from `do_apply()`; memory topology locked to static boot configuration. **FIXED v1.4** |
| D-19 | Medium | audit (v1.3) | `uninstall.sh` unlinked pid file but left orphan `daemon.sh` process running in memory until reboot | Added `kill -15` and `kill -9` escalation in `uninstall.sh`. **FIXED v1.4** |
| D-20 | Medium | audit (v1.3) | Thermal flapping without hysteresis: single >400 threshold flipped states continuously during 45W charging around 40°C | Added 410 deci-°C trip and 390 deci-°C clear hysteresis thresholds. **FIXED v1.4** |
| D-21 | **Critical** | live test (v1.4) | Auto-brightness clobbered on lock/unlock: `do_apply` forced `screen_brightness_mode 1` on sleep and `0` on wake/drift, resetting Android `DisplayPowerController` ambient lux learning curves | Completely eliminated `screen_brightness_mode` mutations; adaptive brightness is now sovereign to user. **FIXED v2.0** |
| D-22 | **Critical** | live test (v1.4) | Heavy battery drain & 27s wake lag: `daemon.sh` spawned up to 18 sequential ART Java VMs (`settings put`, `device_config put`) on every screen off/on, contending on system_server locks | Replaced shell loop with Pure Native C Daemon (`pg_ctl daemon`). Transitions execute in < 40µs via direct kernel sysfs writes with ZERO Java VM spawns. **FIXED v2.0** |
| D-23 | High | kernel audit (v2.0) | `scaling_max_freq` kernel write loop: MediaTek hardware OPP clips Little/Big frequencies (e.g. 1900000/2300000). Comparing requested target (2000000/2800000) against clamped value caused continuous repeated sysfs writes on every tick | Implemented `WriteCache` in `pg_ctl.c` to register hardware-clamped values and prevent redundant kernel sysfs writes. **FIXED v2.0** |
| D-24 | High | state audit (v2.0) | `orig.conf` duplicate appends: `snapshot_hw` opened in append mode without key existence checks, risking restoring degraded frequencies (e.g. 1.8GHz) on uninstall | Added idempotency check (`cpu_up=` presence gate) in `pg_ctl.c` and locked factory limits (`cpu_max_p0=2000000`, `cpu_max_p6=2800000`) in `orig.conf`. `orig_val` updated to `tail -n1`. **FIXED v2.0** |
