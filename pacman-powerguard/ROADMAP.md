# PowerGuard v1.5 Feature Scope & Roadmap Blueprint

Platform target: Nothing Phone (2a) (`Pacman` / A142)  
Chipset: MediaTek MT6886 Dimensity 7200 Pro (TSMC 4nm, 2x Cortex-A715 @ 2.8GHz, 6x Cortex-A510 @ 2.0GHz, Mali-G610 MC4)  
OS: Android 16 (SDK 36) with KernelSU (uid 0)

---

## 1. Overview & Scope Philosophy

PowerGuard is designed as an ultra-lean, low-overhead kernel/hardware profile orchestrator.
Any feature added to PowerGuard **MUST** adhere to the following anti-bloat invariants:
1. **Zero High-Frequency Script Polling**: Loops must run with sleep intervals $\ge 3\text{s}$; high-frequency actions belong in compiled C (`pg_ctl`).
2. **Zero In-Memory Model Runtimes**: Local LLM and heavy AI engines are strictly decoupled into external userland tools and will never run as daemon loops inside the power manager.
3. **No Dynamic Swapoff / ZRAM Resizing**: Keep memory topology static at runtime to prevent kernel loopback writeback lockups (`D-18`).
4. **Verified Sysfs Only**: Never guess a path. Live probe and verify readability/writability as root before coding.

---

## 2. Feature Scopes & Candidates for v1.5

### Scope A: Dynamic CPU Cluster Frequency Caps (`scaling_max_freq`)
- **Motivation**: While `sugov_ext/up_rate_limit_us` controls how *quickly* frequencies ramp, it does not stop MediaTek thermal HAL (`perfserv`) from pinning the big Cortex-A715 cores to 2.8GHz during simple UI tasks.
- **Hardware Interface**:
  - Little Cores (`policy0`): `/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq` (Stock: 2000000)
  - Big Cores (`policy6`): `/sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq` (Stock: 2800000)
- **Tuning Targets**:
  - `battery`: Little 1400MHz, Big 1800MHz (saves up to 40% active CPU energy during video/music streaming).
  - `balanced`: Little 1800MHz, Big 2300MHz (snappy UI with zero micro-stutters, avoids thermal trip).
  - `performance`: Little 2000MHz, Big 2800MHz (uncapped burst).
- **Implementation Mechanism**: Added directly into native `pg_ctl` via `apply_cpu_cap(little_khz, big_khz)`.

---

### Scope B: Cpuset Isolation for Background Apps (`/dev/cpuset`)
- **Motivation**: Heavy background apps (messengers, sync services, analytics) frequently wake the big A715 cores.
- **Hardware Interface**:
  - Background cpuset: `/dev/cpuset/background/cpus` (Current: `0-3`)
  - System-background cpuset: `/dev/cpuset/system-background/cpus` (Current: `0-7`)
- **Tuning Targets**:
  - In `battery` and `balanced` modes, enforce `system-background/cpus` to `0-3` or `0-5` (preventing background tasks from migrating onto Big Cores 6 & 7).
  - Restore to `0-7` in `performance` mode.

---

### Scope C: SoC & Cluster-Aware Multi-Zone Thermal Guard
- **Motivation**: Battery temperature (`/sys/class/power_supply/battery/temp`) has a 30–60 second thermal inertia delay. By the time the battery reaches 41°C, the SoC die might already be at 65°C+.
- **Hardware Interface**:
  - SoC die temp: `/sys/class/thermal/thermal_zone0/temp` (`soc_max`)
  - Big Core clusters: `/sys/class/thermal/thermal_zone1/temp` .. `10`
  - GPU clusters: `/sys/class/thermal/thermal_zone13/temp` (`gpu1`), `14` (`gpu2`)
- **Tuning Targets**:
  - Dual-trip trigger: Trip if `battery_temp >= 410` (41.0°C) **OR** `soc_max >= 62000` (62.0°C).
  - Hysteresis clear: Clear when `battery_temp <= 385` **AND** `soc_max <= 50000`.

---

### Scope D: Battery Protection & Charge Bypass Emulation
- **Motivation**: Overnight charging or heavy gaming on 45W fast charger leads to elevated battery wear and high chassis thermals.
- **Hardware Interface**:
  - Direct battery charging disable: `/sys/class/power_supply/battery/disable` (Verified writable: `1` disables charge, `0` enables normal charge).
- **Tuning Targets**:
  - When in thermal throttling while plugged in, halt charging (`charge_bypass 1`) to eliminate charging heat.
  - Automatically re-enable charging once thermals cool down.

---

## 3. Implementation Status (v1.5)

- [x] **Scope A (Dynamic CPU Caps)**: Implemented in `pg_ctl.c` via `apply_cpu_caps` and wired to `common.sh`.
- [x] **Scope B (Cpuset Isolation)**: Implemented in `pg_ctl.c` via `apply_cpusets` (battery `0-2`/`0-3`, balanced/perf `0-3`/`0-5`).
- [x] **Scope C (Multi-Zone Thermal Guard)**: Implemented in `daemon.sh` with dual battery (41.0°C / 39.0°C) and SoC die (65.0°C / 55.0°C) hysteresis.
- [x] **Scope D (Charge Bypass Control)**: Implemented in `pg_ctl.c` (`charge_bypass`) and automated in `daemon.sh` during thermal events while connected to AC.
- [x] **Fast Display Polling**: Screen wakefulness resolved in $\sim 0\text{ms}$ via `/sys/class/drm/card0-DSI-1/dpms` in `pg_ctl poll_status`, eliminating high-overhead `dumpsys power` Java process invocations.
  - Fast charge toggle: `/sys/class/power_supply/battery/disable` (Verified writable: `1` cuts battery charging, `0` restores).
- **Tuning Targets**:
  - Optional `stop_charge_level` (e.g. at 85% or 90% capacity, write `1` to `disable` to prevent trickle cooking the cell).

---

## 3. Implementation Phasing & Milestones

| Phase | Scope | Risk | Target Artifacts |
|---|---|---|---|
| **Phase 1** | Scope A (CPU Max Freq Caps) | Very Low | `src/pg_ctl.c`, `common.sh`, `tests/` |
| **Phase 2** | Scope B (Background Cpuset Confinement) | Low | `common.sh`, `post-fs-data.sh` |
| **Phase 3** | Scope C (SoC Multi-Zone Thermal Guard) | Low-Med | `daemon.sh`, `src/pg_ctl.c` |
| **Phase 4** | Scope D (Battery Charge Limiter) | Medium | `daemon.sh`, `action.sh` |

---

## 4. Anti-Regression & Verification Protocol
1. Every new tunable must be included in `snapshot_hw` and restored in `restore_all`.
2. All sysfs writes must go through `pg_ctl` with input validation.
3. Every step verified with `python3 -m unittest discover -s tests` before packaging into `pacman-powerguard-v1.5.zip`.
