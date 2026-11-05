# PowerGuard v2.0 Architecture Scope & Roadmap

Platform target: Nothing Phone (2a) (`Pacman` / A142)  
Chipset: MediaTek MT6886 Dimensity 7200 Pro (TSMC 4nm, 2x Cortex-A715 @ 2.8GHz, 6x Cortex-A510 @ 2.0GHz, Mali-G610 MC4)  
OS: Android 16 (SDK 36) with KernelSU (uid 0)

---

## 1. Scope Invariants & Anti-Hallucination Rules

PowerGuard is designed as an ultra-lean, low-overhead kernel/hardware profile engine.
Any feature added to PowerGuard **MUST** adhere to the following binding invariants:
1. **Zero Java VM Spawns in Runtime Loop**: The auto daemon loop runs in pure compiled C (`pg_ctl daemon`). Screen lock/unlock transitions must ONLY execute sub-40µs kernel sysfs writes, completely eliminating ART Java VM (`app_process`) CLI invocations (`settings put`, `device_config put`).
2. **Kernel OPP WriteCache Safety**: Never repeatedly write to sysfs nodes whose read-back value is clamped by kernel hardware OPP tables (e.g. `scaling_max_freq` on MT6886). All sysfs writes in `pg_ctl` pass through `WriteCache`.
3. **Display & Brightness Sovereignty**: Never tamper with `screen_brightness_mode`. Adaptive brightness is user-controlled.
4. **No Dynamic Swapoff / ZRAM Resizing**: Keep memory topology static at runtime to prevent kernel loopback writeback lockups (`D-18`).
5. **Verified Sysfs Only**: Never guess a path. Live probe and verify readability/writability as root before coding.

---

## 2. Implemented Capabilities (v2.0 Milestone)

- [x] **Pure Native C Daemon (`pg_ctl daemon`)**: Completely replaced high-overhead shell loop. CPU overhead dropped to 0.00% (`00:00:00` cumulative CPU time), memory footprint < 1.5MB RSS.
- [x] **Sub-40µs Screen State Engine**: Screen state probed in 2µs via `/sys/class/leds/lcd-backlight/brightness` with DRM DPMS fallback. Zero `dumpsys power` process spawning.
- [x] **Hardware-Safe Write Cache (`WriteCache`)**: Eliminates redundant sysfs write interrupts when kernel power governors clip frequency targets.
- [x] **Multi-Zone Thermal Hysteresis & Charge Bypass**: Dual-zone monitoring (Battery: 43.0°C trip / 39.5°C clear; SoC Die: 70.0°C trip / 56.0°C clear) with automated charge bypass (`/sys/class/power_supply/battery/disable`) under thermal strain.
- [x] **Snapshot Deduplication & Restoration Gate**: `save_orig_hw` guarded against duplicate appends; factory stock baseline (2.0 GHz Little / 2.8 GHz Big) locked against profile degradation.
- [x] **Hybrid Performance Active Mode**: Screen-on balanced profile preserves 100% full CPU clock ceiling (2.0 GHz Cortex-A510 + 2.8 GHz Cortex-A715), 1ms governor surge (`up_rate_limit_us=1000`), and Little-core isolation (`cpusets 0-2 / 0-3`) for stutter-free UI.
- [x] **Polymath-AI -root Runner Integration**: Native support for `-root` / `--root` hardware executor in `polymath-ai`.

---

## 3. Future Scopes & Candidates for v2.1+

### Scope A: Smart Charging Battery Health Ceiling
- **Concept**: User-configurable charging limit (e.g. 80% or 85%) during overnight AC connection using `/sys/class/power_supply/battery/disable`.
- **Target**: Prevents high-voltage trickle degradation without requiring third-party root apps.

### Scope B: Per-App Performance Context Binding
- **Concept**: Dynamic top-app detection via `/dev/cpuset/top-app/tasks` or cgroup v2 monitoring to surge GPU/CPU OPP only when recognized high-load applications (camera, games, LLM runner) are focused.

---

## 4. Verification Protocol
1. Every release must pass `clang -O3 -fPIE -pie -s` with 0 warnings.
2. Verified with live hardware telemetry via `pg_ctl metrics`.
3. Synchronized and flash-ready in `/storage/emulated/0/Download/pacman-powerguard-v2.0.zip`.
