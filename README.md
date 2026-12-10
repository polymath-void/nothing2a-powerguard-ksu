# PowerGuard (`pacman-powerguard`) — Battery, Sleep & Thermal Governor for Nothing Phone (2a)

[![Latest Release](https://img.shields.io/github/v/release/polymath-void/nothing2a-powerguard-ksu?style=flat-square&label=Release&color=blue)](https://github.com/polymath-void/nothing2a-powerguard-ksu/releases/latest)
[![Device](https://img.shields.io/badge/Device-Nothing%20Phone%20(2a)%20%7C%20Pacman%20%7C%20MT6886-111111?style=flat-square)](pacman-powerguard/ARCHITECTURE.md)
[![Android](https://img.shields.io/badge/Android-16%20%2F%2017%20(GKI%205.15%E2%80%936.18)-3DDC84?style=flat-square&logo=android&logoColor=white)](pacman-powerguard/src/pg_ctl.c)
[![Root](https://img.shields.io/badge/Root-KernelSU%20%7C%20KSUN%20%7C%20Magisk-00BFA5?style=flat-square)](pacman-powerguard/customize.sh)
[![Engine](https://img.shields.io/badge/Engine-Native%20Bionic%20C%20(Zero%20VM%20Spawns)-orange?style=flat-square&logo=c&logoColor=white)](pacman-powerguard/src/pg_ctl.c)
[![Tests](https://img.shields.io/badge/Tests-9%20Python%20%2B%2052%20C%20Checks%20Passing-brightgreen?style=flat-square)](tests/test_charge_machine.c)
[![Charging Safety](https://img.shields.io/badge/Battery%20%26%20Charging-100%25%20Factory%20Stock-success?style=flat-square)](pacman-powerguard/RULES.md)

**PowerGuard** is a native C (`pg_ctl`) KernelSU / KernelSU-Next / Magisk battery-saving and multi-zone thermal governance module built specifically for the **Nothing Phone (2a)** (`Pacman` / `A142`, **MediaTek Dimensity 7200 Pro / `MT6886`**) on Android 16 & 17.

It delivers **state-scoped CPU/GPU frequency capping, background cpuset isolation, VM writeback batching, verified Android Doze (`device_idle`), AOD-aware sleep detection, and dynamic 3-zone thermal throttling**—with **zero charging or fuel-gauge interference**.

---

## Safety Assurances & Hard Invariants

Every invariant below is enforced in [`pg_ctl.c`](pacman-powerguard/src/pg_ctl.c), documented in [`RULES.md`](pacman-powerguard/RULES.md) and [`DEFECTS.md`](pacman-powerguard/DEFECTS.md), and regression-checked in [`test_perfbatt.py`](tests/test_perfbatt.py) and [`test_charge_machine.c`](tests/test_charge_machine.c):

1. **100% Untouched Charging & Fuel Gauge ([`RULES.md`](pacman-powerguard/RULES.md#L14-L18), [`DEFECTS.md` D-55–D-57](pacman-powerguard/DEFECTS.md#L61-L63)):**
   - Never writes to `/sys/class/power_supply/battery/disable`, `battery/reset`, or any PMIC / charger registers.
   - Hardware charging curves and the MediaTek MT6375 coulomb counter stay factory stock.
2. **Display Brightness Sovereignty ([`RULES.md`](pacman-powerguard/RULES.md#L38), [`DEFECTS.md` D-21](pacman-powerguard/DEFECTS.md#L30)):**
   - Never modifies `screen_brightness_mode`; Android's adaptive brightness learning curve stays untouched.
3. **Runtime 3-Zone Thermal Hysteresis ([`pg_ctl.c`](pacman-powerguard/src/pg_ctl.c)):**
   - MediaTek thermal zone indices shift across boots and kernel versions (e.g., on `6.18.21` Android 17, `thermal_zone0` is `battery` while `soc_max` is `thermal_zone9` and `shell_max` is `thermal_zone61`). `pg_ctl` resolves `soc_max` and `shell_max`/`shell_back`/`shell_front`/`shell_frame` dynamically by `/sys/class/thermal/thermal_zone*/type` and handles `battery/temp` in **deci-°C** ([`DEFECTS.md` D-04](pacman-powerguard/DEFECTS.md#L13)).
   - **Battery:** Trip `>= 43.0 °C` (`430` deci-°C) → Clear `<= 39.5 °C` (`395` deci-°C)
   - **SoC Die (`soc_max`):** Trip `>= 70.0 °C` (`70000` milli-°C) → Clear `<= 56.0 °C` (`56000` milli-°C)
   - **Skin (`shell_max`):** Trip `>= 45.0 °C` (`45000` milli-°C) → Clear `<= 41.5 °C` (`41500` milli-°C)
   - **Fail-safe degraded mode ([`DEFECTS.md` D-48](pacman-powerguard/DEFECTS.md#L54)):** Unreadable sensors hold the prior guard state rather than faking a clear or trip.
4. **State-Scoped Control & Readback WriteCache ([`ARCHITECTURE.md`](pacman-powerguard/ARCHITECTURE.md#L32-L40), [`DEFECTS.md` D-23, D-25, D-42](pacman-powerguard/DEFECTS.md#L32-L51)):**
   - Contested nodes (`sugov_ext/*`, `/dev/cpuset/*`) are written **only** in throttling profiles (`sleep`, `battery`) and released **once** from the captured stock baseline on wake (`release_contested()`), eliminating vendor PerfHAL write-fights.
   - `WriteCache` records both the attempted value and post-write kernel readback so MediaTek OPP frequency clamping is never repeatedly spammed, while external drift is still re-asserted.
5. **Zero Java VM Spawns on Wake/Sleep ([`ARCHITECTURE.md`](pacman-powerguard/ARCHITECTURE.md#L23-L31), [`DEFECTS.md` D-22](pacman-powerguard/DEFECTS.md#L31)):**
   - Pure native C daemon (`pg_ctl daemon`) using direct `sysfs`/`procfs` I/O and `__system_property_get("debug.tracing.screen_state")` (distinguishing `STATE_ON` from `STATE_DOZE` / AOD and `STATE_OFF`).
   - Measured device overhead ([`ARCHITECTURE.md`](pacman-powerguard/ARCHITECTURE.md#L23-L24)): **`0.3%` of one core**, **`2.8 MB` RSS**, **`32.4 ms`** end-to-end 16-node transition.
6. **Atomic Baseline, Verified Uninstall & Locked `module.prop` ([`DEFECTS.md` D-27, D-28, D-32](pacman-powerguard/DEFECTS.md#L36-L41)):**
   - Persistent stock baseline lives outside `$MODDIR` at `/data/adb/pacman-powerguard/orig.conf` (`tmp + fsync + rename`), with poisoned-capture rejection.
   - `set_description()` uses `flock`, PID-scoped temp files, and metadata self-healing so KernelSU never loses `id=` / `name=` / `version=`.
   - `uninstall.sh` verifies framework settings restoration (`5×10 s` retry) before removing `/data/adb/pacman-powerguard/`.

---

## Profile Matrix (Verified in [`pg_ctl.c`](pacman-powerguard/src/pg_ctl.c))

| Tunable | `sleep` *(Screen Off / AOD)* | `battery` *(Saver / Thermal)* | `balanced` *(Awake)* | `performance` *(Charging / Boost)* |
|---|---|---|---|---|
| `sugov_ext/{up,down}_rate_limit_us` | `25000` / `500` *(managed)* | `20000` / `500` *(managed)* | *released to baseline* | *released to baseline* |
| CPU Max Little / Big (`kHz`) | `1200000` / `1400000` | `1400000` / `1800000` | `2000000` / `2800000` *(OPP-clamped)* | `2000000` / `2800000` |
| `/dev/cpuset/{background,system-background}` | `0-1` / `0-2` *(managed)* | `0-1` / `0-2` *(managed)* | *released to baseline* | *released to baseline* |
| GPU Upbound (`gpu_cust_upbound_freq`) | `692000` | `700000` | `905000` | `1010000` |
| `read_ahead_kb` (`/sys/block/sd*`) | `256` | `512` | `1024` | `1024` |
| VM `dirty_expire` / `dirty_writeback` / `ratio` / `swappiness` | `6000` / `3000` / `25` / `100` | `6000` / `3000` / `25` / `100` | `3000` / `1500` / `20` / `100` | `2000` / `1000` / `30` / `100` |
| `screen_brightness_mode` | **Untouched** | **Untouched** | **Untouched** | **Untouched** |

---

## Installation

1. Download **`pacman-powerguard-v3.2.zip`** from the [GitHub Releases](https://github.com/polymath-void/nothing2a-powerguard-ksu/releases/latest) page.
2. Flash in **KernelSU / KernelSU-Next / Magisk** (or via CLI: `su -W -c 'ksud module install /sdcard/Download/pacman-powerguard-v3.2.zip'`).
3. Reboot once. The default profile is **`auto`** (`sleep` on screen-off/AOD, `performance` while charging, `balanced` when awake, `battery` on thermal trip).

---

## Usage: Raw-Mode TUI Cockpit & CLI

### Interactive TUI (Termux / ADB Shell)
Launch the single-keypress cockpit (no `Enter` required; `termios` non-canonical mode in `v3.2` with 20s timeout):
```sh
su -W -c '/data/adb/modules/pacman-powerguard/bin/pg_ctl action'
```
*(Or simply tap **Action** inside KernelSU Manager to cycle profiles automatically in non-interactive mode.)*

Options:
- `[1]` **Auto** (`sleep` / `balanced` / `performance` + thermal guard)
- `[2]` **Battery** (power-saving caps)
- `[3]` **Balanced** (stock interactive caps)
- `[4]` **Performance** (max headroom)
- `[5]` **Cycle Profile**
- `[6]` **Hardware Drift Audit** (cap-aware `want` vs `live`)
- `[7]` **Full Live Status**
- `[0 / q]` **Exit without changes**

### Direct CLI Commands
```sh
PG=/data/adb/modules/pacman-powerguard/bin/pg_ctl

su -W -c "$PG status"                # Mode, temps (batt/soc/shell), baseline, Doze, drift
su -W -c "$PG metrics"               # Single-line telemetry snapshot
su -W -c "$PG action auto"           # Switch directly without prompt
su -W -c "$PG drift battery"         # Cap-aware hardware drift audit
su -W -c 'sh /data/adb/modules/pacman-powerguard/_selftest.sh'  # Read-only health check
```

---

## Building & Testing From Source

Requires Android Termux or Linux ARM64 toolchain (`clang`, `llvm-strip`, `python3`):

```sh
bash scripts/build.sh
```

The build pipeline (`scripts/build.sh`) enforces four gates before generating `pacman-powerguard-v3.2.zip`:
1. `clang -O3 -Wall -Wextra -Werror` native Bionic C compile + `llvm-strip`
2. `sh -n` syntax validation on every module shell script
3. Python regression suite ([`tests/test_perfbatt.py`](tests/test_perfbatt.py) — **9 tests** including real PTY single-keypress verification)
4. Native C engine unit suite ([`tests/test_charge_machine.c`](tests/test_charge_machine.c) — **52 checks** covering 3-zone thermal hysteresis, runtime zone resolution, `WriteCache`/cap assertions, `flock` locking, baseline poisoning guards, and `module.prop` self-healing)

---

## Documentation & Citations

- [`pacman-powerguard/src/pg_ctl.c`](pacman-powerguard/src/pg_ctl.c) — Native C daemon, 3-zone thermal engine, `WriteCache`, and raw-mode TUI
- [`pacman-powerguard/ARCHITECTURE.md`](pacman-powerguard/ARCHITECTURE.md) — Measured device benchmarks, lifecycle, and state-scoped control model
- [`pacman-powerguard/RULES.md`](pacman-powerguard/RULES.md) — Verified sysfs interface table and hard safety invariants
- [`pacman-powerguard/DEFECTS.md`](pacman-powerguard/DEFECTS.md) — Full append-only defect register (`D-01`–`D-57`)
- [`pacman-powerguard/ROADMAP.md`](pacman-powerguard/ROADMAP.md) — Version history and milestone roadmap
