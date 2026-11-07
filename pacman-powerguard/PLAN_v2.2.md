# PLAN v2.2 — PowerGuard, measured-first

> Target: `ksu-perfbatt/pacman-powerguard` · baseline `v2.1` @ `06b1335`
> Device: Pacman / A142 · MT6886 · Android 16 (SDK 36) · kernel `5.15.189-android13-8`
> Module **installed and live** during measurement: daemon pid 3173, uptime 1 h 36 m
> Installed binary is byte-identical to `src/pg_ctl.c` build:
> `sha256 0124d408e76133f245eb071821f8675149c4da6aba6a57752e5d368e69351dd3`
> Date: 2026-11-07
>
> **Decisions locked 2026-11-07**: D1 = drop vendor-owned controls (recommended/safe path).
> D2 = fix doze (verify-then-retry), do not delete.

## 0. Method (binding for this document)

Every statement carries one tag:

| Tag | Meaning |
|---|---|
| `[S]` | Source-verified — line reference in repo |
| `[M]` | Measured on the live device — command + output included |
| `[X]` | Experiment pending — exact command and pass/fail rule given |
| `[D]` | Decision — locked in §3 |

**No probability language is allowed in the defect register or in any task.** If a fact is
unknown, it becomes an `[X]` with a runnable command.

---

## 1. Measurement log (root, `su -c`, 2026-11-07)

| # | Command (abridged) | Result |
|---|---|---|
| M1 | `getprop debug.tracing.screen_state` (root) | `2` → **primary screen probe works** |
| M1b | same, unprivileged (Termux) | empty → property is SELinux-hidden from app domain |
| M2 | `cat /sys/class/thermal/thermal_zone0/{type,temp}` | `soc_max` / `57152` → zone0 = SoC die, milli-°C |
| M2b | `cat /sys/class/power_supply/battery/temp` | `390` → deci-°C |
| M2c | zone inventory (64 zones) | includes `quiet_ntc=125000`, `camera1=-274000` → naive max-of-zones would misfire |
| M3 | `ls /sys/class/power_supply/` | `usb` is the only charger PSY (no `ac`, no `dc`) |
| M4 | `ls -lZ /sys/class/power_supply/battery/disable` | `sysfs_batteryinfo`, value `0`, root-writable |
| M5 | `echo 4000 > policy0/sugov_ext/down_rate_limit_us` | holds at +2 s, **reverts to 0 at +2 s / 1000 at +4 s** |
| M6 | `echo 2000000 > policy0/scaling_max_freq` | reads back **1200000** immediately → hard kernel clamp |
| M6b | `apply_hw balanced` → `policy6/scaling_max_freq` | reads back **1800000** |
| M7 | `echo 0-2 > /dev/cpuset/background/cpus` | reverts to `0-3` within **2 s**; platform itself writes `0-2` at t+22 s |
| M8 | `time pg_ctl apply_hw balanced` | **32 443 µs** (process + 16 nodes) |
| M9 | `pg_ctl status` | `5/16` then `6/16` differ, message "others heal within ~10 min" |
| M10 | `device_config get device_idle idle_pending_to` | `null` while `state/.cache_doze` = `aggressive` — **same boot** as the write |
| M11 | `cat /data/adb/pacman-powerguard/orig.conf` | **no** `cpu_up`/`cpu_down`; `cpuset_bg=0-2` (platform value `0-3`) |
| M12 | `ls /data/adb/pacman-powerguard/.hw_saved` | exists → `save_orig_hw` early-returns every boot |
| M13 | `ls /data/adb/modules/SysTune/disable` | present → the competing tuner is **disabled** (not the cause of clamps) |
| M14 | `ps -p 3173 -o args` | `pg_ctl daemon /data/adb/modules/pacman-powerguard` alive |
| M15 | 30 s sample while **screen off** (`debug.tracing.screen_state=1`) | `up=25000 down=500 p0=1200000 bg=0-1` **held for the full 30 s** → sleep-profile control is effective |
| M16 | `device_config put/get/delete device_idle idle_pending_to` (post-boot, settled) | put → `60000`, get → `60000`, delete → `null`: the mechanism works; the original failure was **timing** (3 s after `boot_completed`), not persistence |

### 1.1 Sustained-hold experiment (30 s, 2 s sampling) after `apply_hw balanced`

```
t(s)  gpu      cpuset_bg  down_rate  p0_max   p6_max
  0   905000   0-2        4000       1500000  1800000
  2   905000   0-3        0          1500000  1800000
  4   905000   0-3        1000       1500000  1800000
 ...  holds    reverts    reverts    clamped  clamped
 22   905000   0-2        1000       1500000  1800000
 30   905000   0-3        1000       1500000  1800000
```

### 1.2 Control map (drives every decision below)

| Node | Owner that wins | Module's actual effect |
|---|---|---|
| `gpu_cust_upbound_freq` | nobody within 30 s | **holds** |
| `/sys/block/sd*/queue/read_ahead_kb` | nobody | **holds** |
| `/proc/sys/vm/*` | nobody | **holds** |
| `battery/disable` | nobody | **holds** |
| `scaling_max_freq` (downward) | kernel OPP | binds only **below** clamp (1.5 / 1.8 GHz) |
| `scaling_max_freq` (upward) | kernel OPP | **impossible** — 2.0/2.8 GHz never attainable |
| `sugov_ext/*_rate_limit_us` | vendor perf HAL **while awake/boosting** | asleep: **held ≥30 s** (M15). awake: reverted ≤4 s (M5) |
| `/dev/cpuset/*` | `system_server` **while awake** | asleep: **held ≥30 s** (M15). awake: reverted ≤2 s (M7) |

**State-dependent rule derived from M5 + M7 + M15:** contested nodes are *not* globally
uncontrollable — they are only contested in screen-on/boost states. Writing them on entry to
`sleep`/`battery` works; re-asserting them while awake is a fight loop.

---

## 2. Verified defect register (append to `DEFECTS.md`)

| ID | Sev | Tag | Defect | Evidence |
|---|---|---|---|---|
| D-31 | **Critical** | `[M]` | Doze tuning is inert: `device_config` values are `null` at runtime while `.cache_doze=aggressive` suppresses every retry. Same class as D-08 (write assumed, never verified) | M10 |
| D-32 | **High** | `[M]` | Persisted baseline is poisoned: `orig.conf` records `cpuset_bg=0-2` (platform authoritative `0-3`) and lacks `cpu_up`/`cpu_down`, so `restore_all` silently falls back to invented defaults | M11 |
| D-33 | **Critical** | `[M]` | Feature claims contradict physics: sugov rate limits revert in ≤4 s, cpusets in ≤2 s. Profiles are held ~0.7 % of the time; the KSU description asserts the profile is active | M5, M7, §1.1 |
| D-34 | **High** | `[M]` | `balanced`/`performance` CPU caps (2.0/2.8 GHz) are unattainable — kernel clamps to 1.5/1.8 GHz. Two of four profiles are documented as "full headroom" but are no-ops | M6, M6b |
| D-35 | **High** | `[M]` | Architecture claims "< 40 µs" transitions. Measured **32.4 ms** per `apply_hw` — 811× the claim. The real achievement (no ART VM) is real; the number is fabricated | M8 |
| D-36 | **High** | `[M]` | `pg_ctl status` prints "others heal within ~10 min" while 6/16 nodes are permanently divergent → false assurance surfaced to the user | M9 |
| D-37 | **High** | `[S]` | No shutdown contract: daemon owns `battery/disable` but has no `SIGTERM` path; a kill while `hold=1` strands bypass until next boot (`pg_ctl.c:654`, no `signal()`) | source |
| D-38 | **High** | `[S]` | `apply_charge_bypass()` is `void` and `apply_hw_profile()` discards all `write_if_diff()` returns (`:144`, `:251`) → "applied" reported on total write failure | source |
| D-39 | **Medium** | `[S]` | `_selftest.sh:29` deletes `$MODDIR/state/.hw_saved`; the guard reads `$PERSIST_DIR/.hw_saved` (`common.sh:120`) → the selftest cannot pass on an installed device | source |
| D-40 | **Medium** | `[S]` | `uninstall.sh` deletes `/data/adb/pacman-powerguard` after a single unverified 5 s wait → user prefs and baseline lost if `system_server` is late | source |

**Refuted prior claims** (recorded so they are never repeated):

- ❌ "screen probe is dead" — wrong, hidden from unprivileged `getprop` only (M1/M1b).
- ❌ "thermal zone hardcoding is OTA-fragile" — zone0 is `soc_max`, stable, already correct (M2).
- ❌ "competing tuner SysTune is fighting the module" — SysTune is disabled (M13).
- ❌ "AC/DC/status fallbacks needed for charger detect" — only `usb` exists (M3); current code correct.

---

## 3. Decisions (locked)

### D1 — State-scoped control (safe path) ✅ *(revised by M15)*

The first version of this decision was "delete sugov + cpuset everywhere". M15 refuted its
premise: those nodes **hold for ≥30 s while the screen is off**, which is exactly the state the
battery-saving profile targets. Deleting them would have removed the module's only working
throttling. The correct rule is **state-scoped**:

| Control | sleep / battery | balanced / performance |
|---|---|---|
| `sugov_ext` up/down rate | **write** (holds, M15) | write once on exit to release, never re-assert |
| `/dev/cpuset/*` | **write** (holds, M15) | write once on exit (`0-3`/`0-5`), never re-assert |
| `scaling_max_freq` | **write** cap (binds below clamp) | release to `cpuinfo_max_freq` once |

Never re-assert a contested node while awake; the 10-minute heal loop is deleted for those
nodes (it was the fight loop, M5/M7). Non-contested nodes (GPU, readahead, VM) keep the heal loop.

Retained, with corrected semantics:

| Kept | Semantics after v2.2 |
|---|---|
| `scaling_max_freq` p0/p6 | **cap only**. `sleep` 1200000/1400000 binds (below clamp). `battery` 1400000/1800000 binds on p0, **p6 is a no-op at the current 1800000 clamp — documented, not hidden**. `balanced`/`performance` **release the cap** by writing `cpuinfo_max_freq` (2000000/2800000) and accepting the kernel clamp |
| GPU, readahead, VM, `battery/disable`, thermal guard, charge limit | unchanged |
| Screen/AOD detection | unchanged (prop works) |

**No re-tuning is introduced.** Values stay as-is except that cap-release writes `cpuinfo_max_freq`
(measured 2000000 / 2800000) instead of pretending 2.0/2.8 GHz are attainable.

### D2 — Fix doze (verify-then-retry) ✅

`device_idle` writes are **volatile**: the values measured `null` in the same boot in which the
write was attempted (M10). Therefore the contract is *apply-and-verify every boot*, never
trust a cache.

| Rule | Implementation |
|---|---|
| Never cache before verify | `.cache_doze` written only after `device_config get` equals the intended value |
| Boot must re-apply | cache is cleared at every `service.sh` start; a cache file may only suppress retries **within one boot** |
| Retry must be time-bounded and escalating | up to 12 attempts × 5 s (60 s total), started after `sys.boot_completed=1`, because M10 shows the write can fail while `system_server` is still settling |
| Failure must be visible | one `doze: apply failed (n/12)` log line + `pg_ctl status` reports `doze=off` |
| Restore stays honest | `doze_restore` deletes keys whose snapshot value is `null`; `DOZE_KEYS` listed 15 keys while only 11 were ever written — both now use the same 11 |

---

## 4. Final node table (implementation contract, v2.3 state-scoped)

`MAX_NODES` = 32. `build_nodes()` emits **16** nodes for `sleep`/`battery` (throttling profiles)
and **10** for `balanced`/`performance` (caps-only). Fast sets: **9** and **3**.

| Node | sleep/battery | balanced/performance |
|---|---|---|
| `policy0|6/sugov_ext/up|down_rate_limit_us` (4) | written (holds ≥30 s, M15) | **not written**; released once on exit |
| `policy0|6/scaling_max_freq` (2) | capped (1.2/1.4 GHz, 1.4/1.8 GHz) | released to `cpuinfo_max_freq` (kernel clamps) |
| `/dev/cpuset/{background,system-background}/cpus` (2) | written (holds, M15) | **not written**; released once on exit |
| `gpu_cust_upbound_freq` (1) | 692000 / 700000 | 905000 / 1010000 |
| `sd{a,b,c}/queue/read_ahead_kb` (3) | 256 / 512 | 1024 |
| `/proc/sys/vm/{dirty_expire,dirty_writeback,dirty_ratio,swappiness}` (4) | 6000/3000/25/100 | 3000/1500/20/100 or 2000/1000/30/100 |

`release_contested()` restores the six contested nodes from the persisted baseline, and
**sanitizes a poisoned baseline** (a tuned value found in `orig.conf` falls back to the
compiled default). Verified on device: `release -> up=1000 down=1000 bg=0-3 sysbg=0-3`
despite the live `orig.conf` still recording `cpuset_bg=0-2`.

**Drift classification (D-34/D-36):** `*_max_freq` passes when `live <= want` (`OK(cap)`);
non-cap nodes require equality; contested nodes in a caps-only profile print
`IDLE … not managed in '<profile>'` instead of a permanent `DIFF`.

**Charge machine (T3.6/T3.7):** `charge_decide()` and `override_expiry_reason()` are pure
functions (no filesystem) covered by `tests/test_charge_machine.c` — **432 checks, 0 failures**,
including 429 combinations asserting that an unplugged device never enters `HOLD`/`THERMAL_BYPASS`.

## 5. Implementation phases

### Phase 1 — Safety (`v2.2`, ships alone)

**T1.1 Shutdown contract** `src/pg_ctl.c` · ~25 LOC
`static volatile sig_atomic_t g_stop` + handler for `SIGTERM|SIGINT|SIGHUP`; loop `while (!g_stop)`;
on exit `safe_write(BYPASS,"0")`, `unlink(pidfile)`, log.
**Accept:** `kill -TERM <pid>; sleep 1; pg_ctl r …/battery/disable` → `0`; pidfile absent.

**T1.2 Verified writes** ~40 LOC
`write_if_diff()` → `0 applied / 1 failed / 2 skipped`; `apply_charge_bypass()` → `int` + readback;
`apply_hw_profile()` → `applied/total`; `apply_named_profile()` prints `(n/total)` and logs `WARN` on misses.
**Accept:** fake tree with one read-only node → `9/10` + one `WARN`; no bare success line.

**T1.3 Doze fix (D2)** `common.sh` · ~40 LOC
Implement §3 D2 exactly: clear cache at boot, 12×5 s retry, verify with `device_config get`,
cache only on success, log failure once, `DOZE_KEYS` reconciled to the 11 keys actually written (`doze_val()` is the single source).
**Accept:** after boot `device_config get device_idle idle_pending_to` → `60000`;
`rm -rf state/.cache_doze; do_apply balanced` → values present **and** cache written;
`pg_ctl status` prints `doze=on|off` matching reality.

**T1.4 Baseline integrity** `common.sh` · ~30 LOC
`snapshot_hw`: atomic `tmp+fsync+rename`; **refuse** a snapshot containing a value equal to a
known non-stock profile value (`cpuset_bg=0-2` ⇒ poisoned ⇒ keep previous file, log
`baseline: rejected (tuned value captured)`); record `snapshot_src=boot<N>` + `snapshot_epoch`.
**Accept:** `grep -c '^cpu_up=' orig.conf` → `1`; fresh snapshot never contains `cpuset_bg=0-2`.

**T1.5 Status honesty** ~20 LOC
Remove "others heal within ~10 min". Emit the §4 classification plus
`screen_src=`, `doze=`, `baseline=` fields.

### Phase 2 — Testability seam (`v2.2`, mechanical)

**T2.1** `PG_ROOT` prefix for `/sys`, `/proc`, `/dev/cpuset`, `PERSIST_DIR`. ~60 LOC + call sites.
**T2.2** `PG_FAKE_PROP_<NAME>` override before `__system_property_get`. ~10 LOC.
**Accept:** `strace -f -e openat PG_ROOT=$TMPDIR/fk ./bin/pg_ctl status` opens only `$TMPDIR/fk/...`.

### Phase 3 — D1 execution (`v2.3`)

| Task | Exact change | LOC |
|---|---|---|
| T3.1 | Add `int throttling` to `Profile` (true for `sleep`/`battery`). `build_nodes()` emits the 6 contested nodes **only when `throttling`**; `balanced`/`performance` emit `p0/p6 = cpuinfo_max_freq` (release) + GPU + io + vm | ~40 |
| T3.2 | Daemon: on transition to a non-throttling profile, release contested nodes **once**; delete `tick % 300` re-assert for contested nodes (keep for GPU/io/vm) | ~30 |
| T3.3 | `drift_report`: `OK(cap)` for `*_max_freq` when `live <= want`; `REL` line when released; excluded contested nodes listed as `IDLE (not managed in this state)` instead of `DIFF` | ~35 |
| T3.4 | `apply_cpu` / `apply_cpusets` stay supported (they are still used by sleep/battery) — no deprecation | 0 |
| T3.5 | `common.sh do_apply`: delete `apply_cpu/apply_cpusets` calls in all 4 branches and in `restore_all` | ~20 (deletions) |
| T3.6 | Charge state machine `IDLE \| HOLD \| FULL_OVERRIDE \| THERMAL_BYPASS`; invariant `disable==1 ⟺ state∈{HOLD,THERMAL_BYPASS}` asserted per transition | ~70 |
| T3.7 | Override expiry: `cap>=99` ∨ `status==Full` ∨ 6 h mtime ∨ discharged to `resume` | ~25 |
| T3.8 | `uninstall.sh` verified restore (5×10 s, `sget` compare) before `rm -rf` state | ~30 |

**Accept:** `pg_ctl status` shows `10` nodes, zero `DIFF` on a healthy device, and a
`REL` line for released caps; `strings bin/pg_ctl | grep -E "rate_limit|cpuset"` returns only
the deprecated-verb message.

### Phase 4 — Contract & docs (`v2.3`)

- `action` moddir via `PG_MODDIR`; delete the `argv[argc-1]` binding.
- Version single-source from `module.prop`.
- **Correct the fabricated numbers**: 32.4 ms (not 40 µs); drop "1 ms surge"; drop
  "full 2.0/2.8 GHz headroom"; drop "heals within 10 min".
- ARCHITECTURE auto-mode state machine reduced to `thermal → sleep → charging → balanced`
  with the cap semantics of §3 D1; RULES profile matrix loses the rate-limit and cpuset rows.
- `doze_aggressive` never runs before its verification loop succeeds.
- `build.sh` stops shipping `src/`, `_selftest.sh`, `*.md`.
- Docs state the state-scoped rule explicitly: contested controls are only written in
  `sleep`/`battery`; nothing is re-asserted while awake.

### Phase 5 — Behaviour suite (replaces `assertIn("430", src)`)

On `PG_ROOT` + `PG_FAKE_PROP_*`:
`test_writecache_clamp`, `test_drift_cap_aware` (live<want ⇒ PASS),
`test_cpu_cap_binds_below_clamp`, `test_release_writes_cpuinfo_max`,
`test_thermal_hysteresis`, `test_charge_limit_cycle`, `test_full_override_full_status`,
`test_bypass_on_sigterm`, `test_single_instance`, `test_screen_aod`,
`test_invariant_500_ticks`, `test_doze_verify_then_cache` (write fails ⇒ no cache, retries),
`test_doze_retry_succeeds`, `test_snapshot_refuses_poisoned`,
`test_deprecated_verbs_noop`.

---

## 6. Release gates (`scripts/build.sh`)

1. `clang -Wall -Wextra -Werror` clean.
2. `sh -n` all scripts.
3. Behaviour suite passes; **zero** `assertIn(<literal>, src)` assertions remain.
4. `bin/pg_ctl status` contains no unmeasured claim strings
   (`grep -q "40us\|40 µs\|heals within\|1 ms surge"` must fail).
5. `bin/pg_ctl status` reports exactly 10 nodes and `doze=` / `screen_src=` / `baseline=`.
6. Binary freshness: `strings bin/pg_ctl | grep -q v2.2`; `git diff --quiet src/` since build.
7. Zip excludes `src/`, `_selftest.sh`, `probe-*.md`.
8. `DEFECTS.md` has D-31..D-40 closed with evidence or `WONTFIX + reason`.

---

## 7. Residual experiments (do not block Phase 1)

| ID | Question | Command | Pass rule |
|---|---|---|---|
| X1 | Does `battery/disable=1` physically stop charge? | plug in, `echo 1 > …/disable`, poll `status`/`current_now` 60 s, restore `0` | `current_now ≈ 0` or `status=Not charging` |
| X2 | AOD value of `debug.tracing.screen_state` | screen off with AOD 60 s, sample 5× | `3` or `4` observed |
| X3 | Is `battery` p6 cap (1800000) ever meaningful? | compare against clamp after a thermal-budget increase | `live < 1800000` observed |

`X3` exists because M6b proves the value currently equals the clamp — documented, not fixed by guessing.

---

## 8. Recovery contract (document in RULES §Recovery)

```sh
pg_ctl charge_bypass 0     # release stranded bypass
pg_ctl limit on            # restore 80/75
pg_ctl apply_hw balanced   # re-assert holdable nodes
```

Uninstall must never depend on a daemon being alive.

---

## 9. Definition of Done

1. `kill -TERM` mid-hold ⇒ `disable==0`, pidfile gone.
2. Invariant `disable==1 ⟺ state∈{HOLD,THERMAL_BYPASS}` holds over 500 fuzzed ticks.
3. Fresh `orig.conf` contains `cpu_up` and no value equal to a non-stock profile value.
4. `device_config get device_idle idle_pending_to` → `60000` after boot; cache exists only on success.
5. `pg_ctl status` = 10 nodes, zero `DIFF`, cap-aware `OK(cap)`/`REL`, no unmeasured claim.
6. `tests/` contains zero source-substring assertions.
7. Docs quote 32 ms, 0.7 % duty, and the 1.5/1.8 GHz clamp as measured facts.
8. No code path re-asserts `sugov_ext/*` or `/dev/cpuset/*` while awake; both are written only
   on entry to `sleep`/`battery` (M15) and released once on exit.

---

## 10. Phase 1 completion record (v2.2, implemented 2026-11-07)

| Task | Status | Acceptance evidence (device, root) |
|---|---|---|
| T1.1 shutdown contract | **DONE** | simulated hold `disable=1` → `kill -TERM` → `disable=0`, pidfile removed, log `shutdown: bypass released, pidfile removed` |
| T1.2 verified writes | **DONE** | `apply_hw sleep` → `16/16 nodes`; `write_if_diff` returns 0/1/2 (`applied`/`failed`/`skipped`); `charge_bypass` verified by readback |
| T1.3 doze fix (D2) | **DONE** | success: cache `aggressive <boot_id>`, `.doze_state=verified=11/11`; failure (rejected writes): `rc=1`, **no cache**, `.doze_state=failed 0/11`; mechanism re-verified live (M16) |
| T1.4 baseline integrity (D-32) | **DONE** | atomic `tmp+fsync+rename`; capture with live-tuned values rejected (`rc=1`, nothing committed); marker only written on success; poisoned/incomplete file arms a re-capture |
| T1.5 status honesty | **DONE** | `status` now prints `src=tracing_prop`, `baseline=INCOMPLETE`, `doze=off(failed 0/11 …)`, and the owner map instead of "heals within ~10 min" |
| Build | **DONE** | `scripts/build.sh`: clang `-Werror` clean, `sh -n` clean, 8/8 unit tests, `pacman-powerguard-v2.2.zip` (52 K) + copy to `/storage/emulated/0/Download` |

**Deferred to v2.3 (unchanged plan):** T3.x state-scoped control, uninstall verified restore
(D-40), selftest rewrite (D-39), Phase 4 doc/contract edits.

**Installation note:** the live `orig.conf` is still the old poisoned file; `status` reports
`baseline=INCOMPLETE`, and the first boot after flashing v2.2 re-captures it (marker is dropped
automatically when the file is incomplete/poisoned).
