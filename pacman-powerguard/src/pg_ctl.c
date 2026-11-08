#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sched.h>
#include <time.h>
#include <poll.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <sys/file.h>
#include <sys/system_properties.h>
#include <errno.h>

#define PG_VERSION   "v2.7"
#define DEFAULT_MOD  "/data/adb/modules/pacman-powerguard"
/* Persistent state lives OUTSIDE the module dir so KSU reinstall/update cannot wipe it (D-27). */
#define PERSIST_DIR  "/data/adb/pacman-powerguard"
#define PROFILE_FILE PERSIST_DIR "/profile"
#define CHARGE_CONF  PERSIST_DIR "/charge.conf"
#define CHARGE_FULL  PERSIST_DIR "/charge_full"
#define PG_LOG       "/data/adb/ksu-perfbatt.log"
#define PG_LOG_MAX   (512 * 1024)
#define PG_DOZE_STATE PERSIST_DIR "/.doze_state"
#define PG_BASELINE_MARK PERSIST_DIR "/.hw_saved"
#define PG_ACTUATOR_STATE PERSIST_DIR "/.actuator_state"

/* Set by SIGTERM/SIGINT/SIGHUP; checked at the top of every daemon iteration (D-37). */
static volatile sig_atomic_t g_stop = 0;
/* Which screen-state source answered last (reported by `pg_ctl status`). */
static const char *g_screen_src = "(unset)";

#define CPUF   "/sys/devices/system/cpu/cpufreq"
#define PSY    "/sys/class/power_supply"
#define GPU_UB "/sys/module/ged/parameters/gpu_cust_upbound_freq"
#define BYPASS PSY "/battery/disable"

static int safe_read(const char *path, char *buf, size_t max_len) {
    if (!path || !buf || max_len == 0) return 1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 1;
    ssize_t ret = read(fd, buf, max_len - 1);
    close(fd);
    if (ret <= 0) return 1;
    buf[ret] = '\0';
    while (ret > 0 && (buf[ret - 1] == '\n' || buf[ret - 1] == '\r' || buf[ret - 1] == ' ')) {
        buf[--ret] = '\0';
    }
    return 0;
}

static int safe_write(const char *path, const char *val) {
    if (!path || !val) return 1;
    int fd = open(path, O_WRONLY);
    if (fd < 0) return 1;
    size_t len = strlen(val);
    ssize_t ret = write(fd, val, len);
    close(fd);
    return (ret == (ssize_t)len) ? 0 : 1;
}

static void copy_str(char *dst, size_t n, const char *src) {
    strncpy(dst, src, n - 1);
    dst[n - 1] = '\0';
}

static int read_int(const char *path, int def) {
    char b[32];
    return (safe_read(path, b, sizeof(b)) == 0) ? atoi(b) : def;
}

/* Returns 1 only when a real value was read. sysfs reads can transiently return nothing
 * while the power_supply core is firing uevents (observed on battery/capacity), and a
 * fabricated default flipped the charge state machine every tick. */
static int read_int_ex(const char *path, int *out) {
    char b[32];
    for (int attempt = 0; attempt < 3; attempt++) {
        if (safe_read(path, b, sizeof(b)) == 0 && b[0] != '\0') {
            *out = atoi(b);
            return 1;
        }
    }
    return 0;
}

/*
 * Kernel-safe write cache:
 * Prevents continuous redundant sysfs writes when kernel drivers (like MediaTek OPP
 * or thermal governor) clamp a written frequency to a lower allowable ceiling.
 * Stores READ-BACK after write: node holding read-back is a clamp (skip);
 * external changes are drift and get re-asserted (D-25).
 */
typedef struct {
    char path[128];
    char attempted_val[32];
    char readback[32];   /* value the node held right after write ("" = write failed) */
} WriteCache;

static WriteCache g_write_cache[48];
static int g_write_cache_count = 0;
#define WC_MAX ((int)(sizeof(g_write_cache) / sizeof(g_write_cache[0])))

static int write_if_diff(const char *path, const char *val) {
    if (!path || !val) return 1;

    /* 1. Fast read: if file already holds exact value, no write needed */
    char cur[128];
    int have_cur = (safe_read(path, cur, sizeof(cur)) == 0);
    if (have_cur && strcmp(cur, val) == 0) return 2;   /* 2 = already equal */

    WriteCache *e = NULL;
    for (int i = 0; i < g_write_cache_count; i++) {
        if (strcmp(g_write_cache[i].path, path) == 0) {
            e = &g_write_cache[i];
            break;
        }
    }

    /* 2. Clamp vs. drift: skip ONLY if we already wrote this value AND the node still
          holds what the kernel clamped it to. If something else (PowerHAL, vendor perf
          service) changed the node since, it is drift and gets re-asserted. */
    if (e && have_cur && e->readback[0] != '\0' &&
        strcmp(e->attempted_val, val) == 0 && strcmp(e->readback, cur) == 0) {
        return 2;                                       /* 2 = kernel clamp, still held */
    }

    /* 3. Register new path in cache */
    if (!e && g_write_cache_count < WC_MAX) {
        e = &g_write_cache[g_write_cache_count++];
        copy_str(e->path, sizeof(e->path), path);
    }

    int rc = safe_write(path, val);
    if (e) {
        char rb[128];
        copy_str(e->attempted_val, sizeof(e->attempted_val), val);
        if (rc == 0 && safe_read(path, rb, sizeof(rb)) == 0) {
            copy_str(e->readback, sizeof(e->readback), rb);
        } else {
            e->readback[0] = '\0';  /* failed write: allow retry on next pass */
        }
    }
    return rc;
}

/* ---------- single-node helpers (CLI + common.sh fallbacks/restore) ---------- */

static void apply_cpu(const char *up, const char *down) {
    write_if_diff(CPUF "/policy0/sugov_ext/up_rate_limit_us", up);
    write_if_diff(CPUF "/policy0/sugov_ext/down_rate_limit_us", down);
    write_if_diff(CPUF "/policy6/sugov_ext/up_rate_limit_us", up);
    write_if_diff(CPUF "/policy6/sugov_ext/down_rate_limit_us", down);
}

static void apply_cpu_caps(const char *p0_max, const char *p6_max) {
    if (p0_max && *p0_max) write_if_diff(CPUF "/policy0/scaling_max_freq", p0_max);
    if (p6_max && *p6_max) write_if_diff(CPUF "/policy6/scaling_max_freq", p6_max);
}

static void apply_cpusets(const char *bg, const char *sysbg) {
    if (bg && *bg) write_if_diff("/dev/cpuset/background/cpus", bg);
    if (sysbg && *sysbg) write_if_diff("/dev/cpuset/system-background/cpus", sysbg);
}

/*
 * Charge-bypass write with readback verification (D-38).
 * Returns 0 = node holds the requested value, 1 = write rejected or overwritten.
 * The daemon must never report "engaged"/"released" without this returning 0.
 */
static int apply_charge_bypass(const char *val) {
    int rc = write_if_diff(BYPASS, val);
    if (rc == 1) return 1;                  /* open/write failed */

    char rb[32];
    if (safe_read(BYPASS, rb, sizeof(rb)) != 0) return 1;
    return (strcmp(rb, val) == 0) ? 0 : 1;  /* readback is the only truth */
}

static void apply_gpu(const char *khz) {
    write_if_diff(GPU_UB, khz);
}

static void apply_io(const char *kb) {
    DIR *d = opendir("/sys/block");
    if (!d) return;
    struct dirent *de;
    char path[256];
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "sd", 2) == 0) {
            snprintf(path, sizeof(path), "/sys/block/%s/queue/read_ahead_kb", de->d_name);
            write_if_diff(path, kb);
        }
    }
    closedir(d);
}

static void apply_vm(const char *exp, const char *wb, const char *ratio, const char *swap) {
    write_if_diff("/proc/sys/vm/dirty_expire_centisecs", exp);
    write_if_diff("/proc/sys/vm/dirty_writeback_centisecs", wb);
    write_if_diff("/proc/sys/vm/dirty_ratio", ratio);
    write_if_diff("/proc/sys/vm/swappiness", swap);
}

/* ---------- profile table: single source of truth for apply AND drift report ---------- */

typedef struct {
    const char *name;
    int throttling;             /* 1 = this profile owns the contested nodes (sugov + cpusets).
                                   Those nodes are held by the kernel/vendor while AWAKE and
                                   only hold while asleep (PLAN_v2.2 M5/M7/M15), so writing
                                   them is scoped to the throttling profiles. */
    const char *up, *down;      /* sugov_ext rate limits (us) */
    const char *p0, *p6;        /* scaling_max_freq (kHz); 2000000/2800000 == cpuinfo_max == "release" */
    const char *bg, *sysbg;     /* cpusets */
    const char *gpu;            /* GED upbound (kHz) */
    const char *ra;             /* read_ahead_kb */
    const char *exp, *wb, *ratio, *swap;
} Profile;

static const Profile PROFILES[] = {
    /* Deep screen-off sleep: clamp background bursts, batch writebacks (contested nodes HOLD here) */
    { "sleep",        1, "25000", "500",   "1200000", "1400000", "0-1", "0-2", "692000",  "256",  "6000", "3000", "25", "100" },
    /* Manual battery saver / thermal fallback (contested nodes HOLD here too) */
    { "battery",      1, "20000", "500",   "1400000", "1800000", "0-1", "0-2", "700000",  "512",  "6000", "3000", "25", "100" },
    /* Screen-on hybrid: caps released to hardware max, contested nodes NOT managed */
    { "balanced",     0, "1000",  "4000",  "2000000", "2800000", "0-2", "0-3", "905000",  "1024", "3000", "1500", "20", "100" },
    /* Charging / manual boost: same rule as balanced */
    { "performance",  0, "500",   "20000", "2000000", "2800000", "0-3", "0-5", "1010000", "1024", "2000", "1000", "30", "100" },
};

static const Profile *find_profile(const char *name) {
    if (!name) return NULL;
    for (size_t i = 0; i < sizeof(PROFILES) / sizeof(PROFILES[0]); i++) {
        if (strcmp(PROFILES[i].name, name) == 0) return &PROFILES[i];
    }
    return NULL;
}

/* Does this profile own the contested (vendor/system_server-managed) nodes? */
static int profile_throttling(const char *name) {
    const Profile *p = find_profile(name);
    if (p) return p->throttling;
    /* "auto" resolves to whatever the daemon currently runs; assume throttling only for
     * the explicit throttling profiles so the drift report never claims ownership blindly. */
    return 0;
}

typedef struct { char path[128]; char val[32]; } Node;
#define MAX_NODES 32

static int build_nodes(const Profile *p, Node *n, int fast_only) {
    int c = 0;
#define ADD(P, V) do { if (c < MAX_NODES) { copy_str(n[c].path, sizeof(n[c].path), (P)); \
                       copy_str(n[c].val, sizeof(n[c].val), (V)); c++; } } while (0)
    /* Contested nodes: only the throttling profiles own them (M15). */
    if (p->throttling) {
        ADD(CPUF "/policy0/sugov_ext/up_rate_limit_us", p->up);
        ADD(CPUF "/policy0/sugov_ext/down_rate_limit_us", p->down);
        ADD(CPUF "/policy6/sugov_ext/up_rate_limit_us", p->up);
        ADD(CPUF "/policy6/sugov_ext/down_rate_limit_us", p->down);
    }
    ADD(CPUF "/policy0/scaling_max_freq", p->p0);
    ADD(CPUF "/policy6/scaling_max_freq", p->p6);
    if (p->throttling) {
        ADD("/dev/cpuset/background/cpus", p->bg);
        ADD("/dev/cpuset/system-background/cpus", p->sysbg);
    }
    ADD(GPU_UB, p->gpu);
    if (!fast_only) {
        DIR *d = opendir("/sys/block");
        if (d) {
            struct dirent *de;
            char path[128];
            while ((de = readdir(d)) != NULL) {
                if (strncmp(de->d_name, "sd", 2) == 0) {
                    snprintf(path, sizeof(path), "/sys/block/%s/queue/read_ahead_kb", de->d_name);
                    ADD(path, p->ra);
                }
            }
            closedir(d);
        }
        ADD("/proc/sys/vm/dirty_expire_centisecs", p->exp);
        ADD("/proc/sys/vm/dirty_writeback_centisecs", p->wb);
        ADD("/proc/sys/vm/dirty_ratio", p->ratio);
        ADD("/proc/sys/vm/swappiness", p->swap);
    }
#undef ADD
    return c;
}

static int count_nodes(const char *mode, int fast_only) {
    const Profile *p = find_profile(mode);
    if (!p) return 0;
    Node n[MAX_NODES];
    return build_nodes(p, n, fast_only);
}

/* ---------- contested-node release (state-scoped control, D1/M15) ---------- */

/* Look up a key in the persisted baseline; returns `def` when absent. */
static void orig_lookup(const char *key, const char *def, char *out, size_t n) {
    copy_str(out, n, def);
    FILE *f = fopen(PERSIST_DIR "/orig.conf", "r");
    if (!f) return;
    char line[160];
    size_t kl = strlen(key);
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, key, kl) == 0 && line[kl] == '=') {
            char *v = line + kl + 1;
            for (char *q = v; *q; q++) if (*q == '\n' || *q == '\r') { *q = '\0'; break; }
            if (*v) copy_str(out, n, v);
            break;
        }
    }
    fclose(f);
}

/*
 * Release the contested nodes once when leaving a throttling profile.
 * Values come from the persisted baseline (real platform values), never hardcoded,
 * so an OTA that changes the vendor defaults is followed automatically.
 * Returns the number of nodes that landed.
 */
static int release_contested(void) {
    char up[32], dn[32], bg[32], sbg[32];
    orig_lookup("cpu_up",       "1000", up,  sizeof(up));
    orig_lookup("cpu_down",     "1000", dn,  sizeof(dn));
    orig_lookup("cpuset_bg",    "0-3",  bg,  sizeof(bg));
    orig_lookup("cpuset_sysbg", "0-3",  sbg, sizeof(sbg));

    /* A poisoned baseline must not be re-applied as if it were stock (D-32). */
    if (!strcmp(up, "25000") || !strcmp(up, "20000") || !strcmp(up, "500")) copy_str(up, sizeof(up), "1000");
    if (!strcmp(dn, "500") || !strcmp(dn, "20000") || !strcmp(dn, "4000"))  copy_str(dn, sizeof(dn), "1000");
    if (!strcmp(bg, "0-1") || !strcmp(bg, "0-2"))                           copy_str(bg, sizeof(bg), "0-3");
    if (!strcmp(sbg, "0-2") || !strcmp(sbg, "0-1"))                         copy_str(sbg, sizeof(sbg), "0-3");

    struct { const char *path; const char *val; } R[] = {
        { CPUF "/policy0/sugov_ext/up_rate_limit_us",   up  },
        { CPUF "/policy0/sugov_ext/down_rate_limit_us", dn  },
        { CPUF "/policy6/sugov_ext/up_rate_limit_us",   up  },
        { CPUF "/policy6/sugov_ext/down_rate_limit_us", dn  },
        { "/dev/cpuset/background/cpus",                bg  },
        { "/dev/cpuset/system-background/cpus",         sbg },
    };
    int ok = 0;
    for (size_t i = 0; i < sizeof(R) / sizeof(R[0]); i++) {
        if (write_if_diff(R[i].path, R[i].val) != 1) ok++;
    }
    return ok;
}

/*
 * Single-pass hardware profile application.
 * Zero Java VM spawns, zero shell forks, fully cached and kernel-safe.
 * `applied` (optional) receives the number of nodes that landed (0 applied / 1 failed / 2 skipped).
 * Returns 0 on success, 1 when the profile name is unknown.
 */
static int apply_hw_profile(const char *mode, int fast_only, int *applied) {
    const Profile *p = find_profile(mode);
    if (!p) {
        if (applied) *applied = 0;
        return 1;
    }
    Node n[MAX_NODES];
    int c = build_nodes(p, n, fast_only);
    int ok = 0;
    for (int i = 0; i < c; i++) {
        int rc = write_if_diff(n[i].path, n[i].val);
        if (rc != 1) ok++;      /* 0 = written, 2 = already correct or clamp held */
    }
    if (applied) *applied = ok;
    return 0;
}

/* Explicit charge policy states (T3.6). Invariant: battery/disable==1 iff state is
 * HOLD or THERMAL_BYPASS. */
typedef enum { ST_IDLE = 0, ST_HOLD, ST_FULL_OVERRIDE, ST_THERMAL_BYPASS } ChargeState;

static const char *charge_state_name(ChargeState s) {
    switch (s) {
        case ST_HOLD:           return "HOLD";
        case ST_FULL_OVERRIDE:  return "FULL_OVERRIDE";
        case ST_THERMAL_BYPASS: return "THERMAL_BYPASS";
        default:                return "IDLE";
    }
}

/* ---- pure decision helpers (unit-tested by tests/test_charge_machine.c) ---- */

typedef struct {
    int cc_on;              /* charge limit enabled */
    int limit;              /* stop charging at this % */
    int resume;             /* allow charging again at/below this % */
    int cap;                /* battery capacity % */
    int chg;                /* usb/online */
    int thermal;            /* thermal guard tripped */
    int full_override;      /* charge_full flag present */
    int status_full;        /* battery/status == "Full" */
    ChargeState prev;
} ChargeInput;

/* Returns the reason an active one-shot override must end, or NULL to keep it.
 * age_s < 0 means the file timestamp is unknown. */
static const char *override_expiry_reason(int cap, int status_full, long age_s,
                                          int chg, int resume, int unplugged_ticks) {
    if (cap >= 99)                              return "cap>=99";
    if (status_full)                            return "status=Full";
    if (age_s > (long)6 * 3600)                 return "expired 6h";
    if (chg == 0 && unplugged_ticks >= 3)       return "unplugged (override abandoned)";
    if (chg == 0 && cap <= resume)              return "discharged to resume";
    return NULL;
}

/* The whole charge policy in one pure function: no filesystem, no globals. */
static ChargeState charge_decide(const ChargeInput *in) {
    if (in->thermal && in->chg == 1) return ST_THERMAL_BYPASS;
    if (in->full_override)           return ST_FULL_OVERRIDE;
    int hold = 0;
    if (in->cc_on && in->chg == 1) {
        if (in->cap >= in->limit) hold = 1;
        else if (in->prev == ST_HOLD && in->cap > in->resume) hold = 1;
    }
    return hold ? ST_HOLD : ST_IDLE;
}

/* Charger presence (D-49). Measured: this device charges over a USB-PD PPS path where
 * `usb/online` stays 0 while `primary_chg/online` is 5 and `battery/status` is "Charging".
 * The framework itself reports "AC powered: true" in `dumpsys battery`. Using usb/online
 * alone made the charge limit, the thermal bypass and the charging profile unreachable. */
static int presence_from(int usb, int primary, int ac, int dc, int wireless, const char *status) {
    if (primary != 0 || usb == 1 || ac == 1 || dc == 1 || wireless == 1) return 1;
    if (status && (strcmp(status, "Charging") == 0 || strcmp(status, "Full") == 0)) return 1;
    return 0;
}

static int charger_present(void) {
    char st[32] = "";
    safe_read(PSY "/battery/status", st, sizeof(st));
    return presence_from(read_int(PSY "/usb/online", 0),
                         read_int(PSY "/primary_chg/online", 0),
                         read_int(PSY "/ac/online", 0),
                         read_int(PSY "/dc/online", 0),
                         read_int(PSY "/wireless/online", 0),
                         st);
}

/* A Li-ion SoC is only believable if it agrees with the pack voltage. Observed failure:
 * capacity=50% at 4251 mV while the kernel gauge itself computed soc:88.18 / fg_v_soc:88.18.
 * Acting on such a value would hold or release charging at a nonsense threshold. */
static int cap_voltage_consistent(int cap, int voltage_uv) {
    if (cap < 0 || cap > 100) return 0;
    int mv = voltage_uv / 1000;
    if (mv <= 0) return 1;                       /* no voltage: nothing to contradict */
    if (mv >= 4150 && cap < 75) return 0;        /* 4.15 V+ cannot be below ~75 % */
    if (mv <= 3750 && cap > 55) return 0;        /* 3.75 V- cannot be above ~55 % */
    if (mv <= 3650 && cap > 25) return 0;        /* 3.65 V- cannot be above ~25 % */
    return 1;
}

/* Thermal hysteresis as a pure function. Inputs: battery deci-C, SoC milli-C, previous
 * state. Unreadable sensors read as <=0 and are treated as "no measurement", never as 0 C
 * (the old inline logic silently disabled the guard when a node was missing). */
typedef struct {
    int throttled;       /* new state */
    int measured;        /* at least one zone produced a real reading */
    const char *event;   /* "trip" | "clear" | "degraded" | NULL */
} ThermalResult;

static ThermalResult thermal_decide(int batt_dc, int soc_mc, int throttled) {
    ThermalResult r = { throttled, (batt_dc > 0 || soc_mc > 0), NULL };
    if (!r.measured) {
        r.event = "degraded";        /* no opinion: keep state, never fake a clear */
        return r;
    }
    if (throttled) {
        int batt_cool = (batt_dc <= 0) || (batt_dc <= 395);
        int soc_cool  = (soc_mc  <= 0) || (soc_mc  <= 56000);
        if (batt_cool && soc_cool) { r.throttled = 0; r.event = "clear"; }
        return r;
    }
    if ((batt_dc > 0 && batt_dc >= 430) || (soc_mc > 0 && soc_mc >= 70000)) {
        r.throttled = 1;
        r.event = "trip";
    }
    return r;
}

/* Cap-honored assertion: a frequency cap clamped *lower* by the kernel is still enforced. */
static int node_ok(const char *path, const char *want, const char *live) {
    if (!live || !*live) return 0;
    if (strstr(path, "scaling_max_freq") != NULL) return atoi(live) <= atoi(want);
    return strcmp(live, want) == 0;
}

/* Prints want vs live for every node of a profile. Returns number of differing nodes.
 * Cap-aware: for scaling_max_freq the assertion is "cap honored" (live <= want), because the
 * kernel OPP clamp legitimately lowers it (M6). Contested nodes are only listed for the
 * throttling profiles; elsewhere they are reported as IDLE rather than as failures. */
static int drift_report(const char *eff) {
    if (!eff || strcmp(eff, "auto") == 0) eff = "balanced";
    const Profile *p = find_profile(eff);
    if (!p) {
        printf("drift: no hardware table for '%s' (stock = kernel/init values)\n", eff ? eff : "?");
        return 0;
    }
    Node n[MAX_NODES];
    int c = build_nodes(p, n, 0), diffs = 0;
    printf("drift report (profile=%s%s):\n", p->name, p->throttling ? ", throttling" : ", caps-only");
    for (int i = 0; i < c; i++) {
        char live[64] = "(unreadable)";
        int have = (safe_read(n[i].path, live, sizeof(live)) == 0);
        int is_cap = (strstr(n[i].path, "scaling_max_freq") != NULL);
        int ok = have && node_ok(n[i].path, n[i].val, live);
        const char *tag = ok ? (is_cap ? "OK(cap)" : "OK") : "DIFF";
        if (!ok) diffs++;
        const char *shortp = strrchr(n[i].path, '/');
        const char *parent = n[i].path;
        for (const char *s = n[i].path; s < shortp; s++) if (*s == '/') parent = s + 1;
        printf("  %-7s %-36s want=%-8s live=%s\n", tag, parent, n[i].val, live);
    }
    if (!p->throttling) {
        printf("  IDLE    sugov_ext/* + /dev/cpuset/*          not managed in '%s'"
               " (vendor perf HAL / system_server own them while awake)\n", p->name);
    }
    printf("drift: %d/%d differ", diffs, c);
    if (diffs) printf(" (owners: scaling_max_freq=kernel OPP clamp, sugov/perf HAL, cpuset=system_server)");
    printf("\n");
    return diffs;
}

/* Per-boot hardware baseline. Called from service.sh AFTER sys.boot_completed and BEFORE any
 * PowerGuard mutation, so it captures Android/init stock (not pre-init kernel defaults, D-28).
 * Overwrites: sysfs resets every boot, so a fresh snapshot is always the truth. */
/* Declared here because snapshot_hw (below) must be able to log rejections. */
static void daemon_log(const char *msg);

/*
 * Per-install hardware baseline (once-ever; guarded by PG_BASELINE_MARK in the shell wrapper).
 * Written atomically (tmp + rename) and validated before it can replace a good baseline (D-32):
 *  - must contain cpu_up= / cpu_down= / cpu_max_p0=, otherwise the snapshot was taken too early
 *  - must not contain a value that equals a tuned profile value (cpuset_bg=0-2), which is how
 *    the live device's baseline got poisoned
 */
static int snapshot_is_sane(const char *path, char *missing, size_t mn) {
    FILE *f = fopen(path, "r");
    if (!f) { if (mn) copy_str(missing, mn, "unreadable"); return 0; }
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);
    if (mn) missing[0] = '\0';
    /* cpu_up/cpu_down are the two nodes that prove the capture happened before PowerGuard
     * mutated anything; cpuinfo_max_freq has a documented fallback in restore_all. */
    static const char *need[] = { "cpu_up=", "cpu_down=" };
    int ok = 1;
    for (size_t i = 0; i < sizeof(need) / sizeof(need[0]); i++) {
        if (!strstr(buf, need[i])) {
            ok = 0;
            if (mn) {
                size_t l = strlen(missing);
                snprintf(missing + l, mn - l, "%s%s", l ? "," : "", need[i]);
            }
        }
    }
    return ok;
}

/* Reject a capture that already contains one of PowerGuard's own tuned values.
 * Comparing against the module's profile tables (not a hardcoded "stock") keeps this
 * correct across OTA changes to the vendor defaults, while still catching the observed
 * poisoning: cpuset_bg=0-2 (platform 0-3), cpu_down=4000 (stock 1000). */
static int snapshot_looks_poisoned(const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    char buf[8192];
    size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    buf[n] = '\0';
    fclose(f);

    static const char *pats[] = {
        /* Only sugov rate limits are unambiguous: stock is 1000/1000 (verified), and no
         * caps-only profile writes them. Cpuset values are NOT evidence — the platform
         * itself alternates background/cpus between 0-2 and 0-3 (measured). */
        "cpu_up=25000", "cpu_up=20000", "cpu_up=500",
        "cpu_down=500", "cpu_down=20000", "cpu_down=4000",
    };
    for (size_t i = 0; i < sizeof(pats) / sizeof(pats[0]); i++) {
        if (strstr(buf, pats[i]) != NULL) return 1;
    }
    return 0;
}

static int snapshot_hw(const char *orig_file) {
    char tmp[320], line[160];
    snprintf(tmp, sizeof(tmp), "%s.tmp", orig_file);

    FILE *fp = fopen(tmp, "w");
    if (!fp) return 1;

    static const struct { const char *key, *path; } K[] = {
        { "cpu_up",       CPUF "/policy0/sugov_ext/up_rate_limit_us" },
        { "cpu_down",     CPUF "/policy0/sugov_ext/down_rate_limit_us" },
        { "gpu_up",       GPU_UB },
        { "vm_expire",    "/proc/sys/vm/dirty_expire_centisecs" },
        { "vm_writeback", "/proc/sys/vm/dirty_writeback_centisecs" },
        { "vm_ratio",     "/proc/sys/vm/dirty_ratio" },
        { "vm_swap",      "/proc/sys/vm/swappiness" },
        { "cpu_max_p0",   CPUF "/policy0/cpuinfo_max_freq" },
        { "cpu_max_p6",   CPUF "/policy6/cpuinfo_max_freq" },
        { "cpuset_bg",    "/dev/cpuset/background/cpus" },
        { "cpuset_sysbg", "/dev/cpuset/system-background/cpus" },
    };
    char buf[128];
    for (size_t i = 0; i < sizeof(K) / sizeof(K[0]); i++) {
        if (safe_read(K[i].path, buf, sizeof(buf)) == 0) fprintf(fp, "%s=%s\n", K[i].key, buf);
    }

    DIR *d = opendir("/sys/block");
    if (d) {
        struct dirent *de;
        char path[256];
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "sd", 2) == 0) {
                snprintf(path, sizeof(path), "/sys/block/%s/queue/read_ahead_kb", de->d_name);
                if (safe_read(path, buf, sizeof(buf)) == 0) fprintf(fp, "ra_%s=%s\n", de->d_name, buf);
            }
        }
        closedir(d);
    }

    /* Provenance: which boot produced this baseline. */
    if (safe_read("/proc/sys/kernel/random/boot_id", buf, sizeof(buf)) == 0) {
        snprintf(line, sizeof(line), "snapshot_boot=%s\n", buf);
        fputs(line, fp);
    }
    fprintf(fp, "snapshot_epoch=%ld\n", (long)time(NULL));

    int flushed = (fflush(fp) == 0);
    if (flushed) fsync(fileno(fp));
    fclose(fp);

    char missing[64];
    if (!flushed || !snapshot_is_sane(tmp, missing, sizeof(missing))) {
        char msg[160];
        snprintf(msg, sizeof(msg), "baseline: rejected (missing: %s) — capture too early",
                 missing[0] ? missing : "write failed");
        unlink(tmp);
        daemon_log(msg);
        return 1;
    }
    if (snapshot_looks_poisoned(tmp)) {
        /* Never install a baseline that already contains our own tuned values (D-32).
         * Rejecting is self-healing: the caller skips all mutations this boot, so the
         * retry on the next boot captures genuine platform values. */
        unlink(tmp);
        daemon_log("baseline: rejected (tuned value captured) — no mutations this pass");
        return 1;
    }
    if (rename(tmp, orig_file) != 0) {
        unlink(tmp);
        return 1;
    }
    daemon_log("baseline: captured (atomic)");
    return 0;
}

static int pin_pid(pid_t pid, const char *core_str) {
    cpu_set_t cpuset;
    CPU_ZERO(&cpuset);

    char *dup = strdup(core_str);
    if (!dup) return 1;

    char *saveptr = NULL;
    char *token = strtok_r(dup, ",", &saveptr);
    while (token) {
        int core = atoi(token);
        if (core >= 0 && core < CPU_SETSIZE) CPU_SET(core, &cpuset);
        token = strtok_r(NULL, ",", &saveptr);
    }
    free(dup);

    if (sched_setaffinity(pid, sizeof(cpu_set_t), &cpuset) != 0) {
        perror("sched_setaffinity");
        return 1;
    }
    return 0;
}

/*
 * Screen state detection: Sub-50ns property read with AOD support + hardware fallback.
 * Android DisplayPowerController sets debug.tracing.screen_state:
 *   1 = STATE_OFF
 *   2 = STATE_ON (Interactive awake)
 *   3 = STATE_DOZE (Always-On Display / Ambient)
 *   4 = STATE_DOZE_SUSPEND (AOD sleeping)
 * Therefore: ONLY state 2 is interactive awake! AOD (3, 4) or OFF (1) is treated as sleep.
 */
static int is_screen_awake(void) {
    char prop[PROP_VALUE_MAX];
    if (__system_property_get("debug.tracing.screen_state", prop) > 0 && prop[0] != '\0') {
        g_screen_src = "tracing_prop";
        return (prop[0] == '2') ? 1 : 0;
    }
    char buf[32];
    if (safe_read("/sys/class/leds/lcd-backlight/brightness", buf, sizeof(buf)) == 0) {
        g_screen_src = "backlight";
        return (atoi(buf) > 0) ? 1 : 0;
    }
    if (safe_read("/sys/class/drm/card0-DSI-1/dpms", buf, sizeof(buf)) == 0) {
        g_screen_src = "dpms";
        if (strcmp(buf, "Off") == 0) return 0;
        if (strcmp(buf, "On") == 0) return 1;
    }
    g_screen_src = "fallback_awake";
    return 1;
}

static void daemon_log(const char *msg) {
    struct stat st;
    if (stat(PG_LOG, &st) == 0 && st.st_size > PG_LOG_MAX) {
        rename(PG_LOG, PG_LOG ".old");  /* single-generation rotation */
    }
    FILE *fp = fopen(PG_LOG, "a");
    if (!fp) return;
    time_t now = time(NULL);
    struct tm tm_info;
    localtime_r(&now, &tm_info);
    char tbuf[32];
    strftime(tbuf, sizeof(tbuf), "%F %T", &tm_info);
    fprintf(fp, "[%s] %s\n", tbuf, msg);
    fclose(fp);
}

/* ---------- charge policy ---------- */

typedef struct { int on, limit, resume, actuator_disable; } ChargeCfg;

/* charge.conf: "<on|off> <limit> <resume>", e.g. "on 80 75". Missing file = on 80 75. */
static void read_charge_cfg(ChargeCfg *c) {
    c->on = 1; c->limit = 80; c->resume = 75; c->actuator_disable = 0;
    char buf[96], st[8] = "on", act[24] = "";
    int l = 80, r = 75;
    if (safe_read(CHARGE_CONF, buf, sizeof(buf)) != 0) return;
    int k = sscanf(buf, "%7s %d %d %23s", st, &l, &r, act);
    if (k >= 1) c->on = (strcmp(st, "off") != 0);
    if (k >= 3 && l >= 50 && l <= 100 && r >= 40 && r < l) { c->limit = l; c->resume = r; }
    /* Writing battery/disable is OPT-IN only: measured to be a no-op for charging AND to
     * corrupt the published SoC on this firmware (capacity 50%% at 4.25 V). */
    c->actuator_disable = (k >= 4 && strcmp(act, "actuator=disable") == 0);
}

/* ---------- KSU manager status line (module.prop description) ---------- */

static void set_description(const char *moddir, const char *desc) {
    static char last[320];
    if (strcmp(last, desc) == 0) return;
    char path[256], tmp[272], line[512];
    snprintf(path, sizeof(path), "%s/module.prop", moddir);
    snprintf(tmp, sizeof(tmp), "%s/module.prop.tmp", moddir);
    FILE *in = fopen(path, "r");
    if (!in) return;
    FILE *out = fopen(tmp, "w");
    if (!out) { fclose(in); return; }
    int done = 0;
    while (fgets(line, sizeof(line), in)) {
        if (strncmp(line, "description=", 12) == 0) {
            fprintf(out, "description=%s\n", desc);
            done = 1;
        } else {
            fputs(line, out);
        }
    }
    if (!done) fprintf(out, "description=%s\n", desc);
    fclose(in);
    if (fclose(out) == 0 && rename(tmp, path) == 0) copy_str(last, sizeof(last), desc);
    else unlink(tmp);
}

static void kv_get(const char *buf, const char *key, char *out, size_t n) {
    out[0] = '\0';
    size_t kl = strlen(key);
    for (const char *s = buf; s && *s; ) {
        while (*s == ' ' || *s == '\n') s++;
        if (strncmp(s, key, kl) == 0 && s[kl] == '=') {
            s += kl + 1;
            size_t i = 0;
            while (s[i] && s[i] != ' ' && s[i] != '\n' && i + 1 < n) { out[i] = s[i]; i++; }
            out[i] = '\0';
            return;
        }
        s = strpbrk(s, " \n");
    }
}

/* ---------- atomic profile setter for action triggers & CLI ---------- */

static int apply_named_profile(const char *name) {
    if (!name || !*name) return 1;
    mkdir(PERSIST_DIR, 0755);
    FILE *fp = fopen(PROFILE_FILE, "w");
    if (!fp) return 1;
    fprintf(fp, "%s\n", name);
    fclose(fp);

    int applied = 0, total = 0;
    const char *target = (strcmp(name, "auto") == 0) ? "balanced" : name;
    if (apply_hw_profile(target, 0, &applied) != 0) return 1;
    total = count_nodes(target, 0);

    char msg[160];
    if (strcmp(name, "auto") == 0) {
        snprintf(msg, sizeof(msg), "action: profile set to auto (balanced primed, %d/%d nodes%s)",
                 applied, total, applied == total ? "" : " — WARN rejected nodes");
        printf("Profile set to: auto (hybrid balanced active) — %d/%d nodes\n", applied, total);
    } else {
        snprintf(msg, sizeof(msg), "action: profile set to %s (%d/%d nodes%s)",
                 name, applied, total, applied == total ? "" : " — WARN rejected nodes");
        printf("Profile set to: %s (%d/%d nodes)\n", name, applied, total);
    }
    daemon_log(msg);
    return 0;
}

static int cycle_profile(void) {
    char cur[32] = "auto";
    safe_read(PROFILE_FILE, cur, sizeof(cur));
    const char *next = "battery";
    if (strcmp(cur, "battery") == 0) next = "balanced";
    else if (strcmp(cur, "balanced") == 0) next = "performance";
    else if (strcmp(cur, "performance") == 0) next = "auto";
    else next = "battery";

    printf("\n>>> Advancing Profile: %s -> %s\n", cur, next);
    return apply_named_profile(next);
}

static int toggle_full_charge(void) {
    mkdir(PERSIST_DIR, 0755);
    if (access(CHARGE_FULL, F_OK) == 0) {
        unlink(CHARGE_FULL);
        daemon_log("action: immediate full charge cancelled");
        printf("\n>>> Immediate Full Charge: CANCELLED (Normal 80%% battery limit restored)\n");
    } else {
        FILE *fp = fopen(CHARGE_FULL, "w");
        if (fp) { fprintf(fp, "1\n"); fclose(fp); }
        int rc = apply_charge_bypass("0");
        if (rc != 0) {
            unlink(CHARGE_FULL);            /* do not leave a flag the hardware ignores */
            daemon_log("action: immediate full charge FAILED (battery/disable not verified)");
            printf("\n>>> Immediate Full Charge: FAILED — battery/disable did not accept 0\n");
            return 1;
        }
        daemon_log("action: immediate full charge engaged");
        printf("\n>>> Immediate Full Charge: flagged (advisory — actuator unverified on this firmware)\n");
    }
    return 0;
}

static int toggle_charge_limit(const char *arg) {
    mkdir(PERSIST_DIR, 0755);
    ChargeCfg cc;
    read_charge_cfg(&cc);
    if (arg && strcmp(arg, "on") == 0) cc.on = 1;
    else if (arg && strcmp(arg, "off") == 0) cc.on = 0;
    else cc.on = !cc.on;

    FILE *fp = fopen(CHARGE_CONF, "w");
    if (fp) {
        fprintf(fp, "%s %d %d\n", cc.on ? "on" : "off", cc.limit, cc.resume);
        fclose(fp);
    }
    if (!cc.on && apply_charge_bypass("0") != 0) {
        daemon_log("action: limit disabled but battery/disable=0 not verified");
        printf("\n>>> WARN: battery/disable did not accept 0 (check SELinux/sysfs)\n");
    }
    printf("\n>>> Battery Protection Limit: %s (%d%% cap, resume at %d%%)\n",
           cc.on ? "ENABLED" : "DISABLED", cc.limit, cc.resume);
    return 0;
}

/* Forward declarations */
static int cmd_status(const char *moddir);

/*
 * KernelSU Action Trigger Cockpit:
 * - Direct CLI argument dispatch (cycle, full, limit, drift, status, <profile>).
 * - Interactive menu with 3.5s STDIN poll timeout for KSU Action button taps.
 * - Zero hanging in non-interactive shells.
 */
static int cmd_action(int argc, char **argv, const char *moddir) {
    if (argc >= 3) {
        const char *sub = argv[2];
        if (strcmp(sub, "cycle") == 0) return cycle_profile();
        if (strcmp(sub, "full") == 0 || strcmp(sub, "charge_full") == 0) return toggle_full_charge();
        if (strcmp(sub, "limit") == 0) {
            return toggle_charge_limit((argc >= 4) ? argv[3] : NULL);
        }
        if (strcmp(sub, "drift") == 0) {
            char mode[32] = "auto";
            safe_read(PROFILE_FILE, mode, sizeof(mode));
            return drift_report(mode);
        }
        if (strcmp(sub, "status") == 0) return cmd_status(moddir);
        if (strcmp(sub, "auto") == 0 || strcmp(sub, "battery") == 0 ||
            strcmp(sub, "balanced") == 0 || strcmp(sub, "performance") == 0) {
            return apply_named_profile(sub);
        }
    }

    char mode[32] = "auto", rt[256] = "", rtfile[256], eff[32] = "auto";
    safe_read(PROFILE_FILE, mode, sizeof(mode));
    snprintf(rtfile, sizeof(rtfile), "%s/state/runtime", moddir);
    safe_read(rtfile, rt, sizeof(rt));
    kv_get(rt, "eff", eff, sizeof(eff));
    if (!eff[0] || strcmp(mode, "auto") != 0) copy_str(eff, sizeof(eff), mode);

    int temp = read_int(PSY "/battery/temp", 0);
    int soc = read_int("/sys/class/thermal/thermal_zone0/temp", 0);
    int chg = charger_present();
    int cap = read_int(PSY "/battery/capacity", -1);
    ChargeCfg cc;
    read_charge_cfg(&cc);
    int full_override = (access(CHARGE_FULL, F_OK) == 0);

    printf("====================================================\n");
    printf("        PowerGuard %s — Kernel Action Trigger        \n", PG_VERSION);
    printf("====================================================\n");
    printf(" Active Profile : %s (effective: %s)\n", mode, eff);
    printf(" Display State  : %s\n", is_screen_awake() ? "AWAKE (Interactive)" : "SLEEP / AOD");
    printf(" Battery / Temp : %d%% | %d.%dC (Battery) | %d.%dC (SoC)\n",
           cap, temp / 10, abs(temp % 10), soc / 1000, abs((soc % 1000) / 100));
    printf(" Power Source   : %s\n", chg ? "PLUGGED IN (Charging/Bypass)" : "DISCHARGING (Battery)");
    printf(" Charge Limit   : %s (%d%% stop / %d%% resume) | ADVISORY | Override: %s\n",
           cc.on ? "ON" : "OFF", cc.limit, cc.resume, full_override ? "100% ONE-SHOT ON" : "OFF");
    printf(" Thermal Guard  : %s\n", (temp >= 430 || soc >= 70000) ? "THROTTLED" : "NORMAL (OK)");
    printf("====================================================\n");
    printf(" Select Action:\n");
    printf("   [1] Advance Profile Cycle (auto -> batt -> bal -> perf)\n");
    printf("   [2] Toggle Immediate Full Charge (100%% One-Shot Cycle)\n");
    printf("   [3] Toggle Charge Limit (%s) [ADVISORY — not enforced on this firmware]\n",
           cc.on ? "Turn OFF" : "Turn ON 80/75%");
    printf("   [4] Hardware Drift Audit (Live Kernel Sysfs vs Target)\n");
    printf("   [5] Exit / Status Only\n");
    printf("----------------------------------------------------\n");
    printf(" Auto-advancing profile in 3.5s... Enter [1-5]: ");
    fflush(stdout);

    struct pollfd pfd = { .fd = STDIN_FILENO, .events = POLLIN, .revents = 0 };
    int poll_ret = poll(&pfd, 1, 3500);

    if (poll_ret > 0 && (pfd.revents & POLLIN)) {
        char ch = 0;
        if (read(STDIN_FILENO, &ch, 1) > 0) {
            printf("%c\n", ch);
            switch (ch) {
                case '1': return cycle_profile();
                case '2': return toggle_full_charge();
                case '3': return toggle_charge_limit(NULL);
                case '4': return drift_report(eff);
                case '5': printf("Exiting without changes.\n"); return 0;
                default:
                    printf("Unknown selection '%c'. Advancing profile.\n", ch);
                    return cycle_profile();
            }
        }
    }

    /* Timeout expired or non-interactive KSU tap */
    printf("\n[Auto-Action] Timeout or non-interactive tap -> Advancing profile cycle.\n");
    return cycle_profile();
}

/* Boot identity + "already applied" marker: closes the baseline capture window (D-32). */
static char g_boot_id[64];

static void read_boot_id(void) {
    if (safe_read("/proc/sys/kernel/random/boot_id", g_boot_id, sizeof(g_boot_id)) != 0) {
        g_boot_id[0] = '\0';
    }
}

static void mark_applied(void) {
    if (!g_boot_id[0]) return;
    FILE *f = fopen(PERSIST_DIR "/.applied_boot", "w");
    if (!f) return;
    fprintf(f, "%s\n", g_boot_id);
    fclose(f);
}

/* Single-instance lock (flock). The pidfile alone was racy: two starts could both pass the
 * check, and a reused PID running any `pg_ctl <cmd>` blocked a legitimate start. Returns the
 * open fd (held for the process lifetime) or -1 when another instance owns the lock. */
static int acquire_instance_lock(const char *path) {
    int fd = open(path, O_CREAT | O_RDWR | O_CLOEXEC, 0644);
    if (fd < 0) return -1;
    if (flock(fd, LOCK_EX | LOCK_NB) != 0) {
        close(fd);
        return -1;
    }
    if (ftruncate(fd, 0) == 0) {
        char b[32];
        int n = snprintf(b, sizeof(b), "%d\n", (int)getpid());
        if (n > 0) { ssize_t w = write(fd, b, (size_t)n); (void)w; }
    }
    return fd;
}

static void on_stop_signal(int sig) {
    (void)sig;
    g_stop = 1;         /* handler is async-signal-safe: flag only, no stdio */
}



/*
 * Native C Zero-Overhead Hybrid Daemon.
 * - Zero shell forks, zero Java VM (settings/device_config) spawns on wake/sleep.
 * - 1 s wake detection. Measured `apply_hw` transition = 32.4 ms end-to-end (PLAN_v2.2 §1 M8);
 *   the earlier "<40us" claim was a single-syscall number, not a transition.
 * - Thermal guard + charge limit run in EVERY mode (D-26); profiles only in auto.
 * - SIGTERM/SIGINT/SIGHUP release the charge bypass and remove the pidfile before exit (D-37).
 */
static int run_daemon(const char *moddir) {
    char pidfile[256], rtfile[256], logmsg[256];
    snprintf(pidfile, sizeof(pidfile), "%s/state/daemon.pid", moddir);
    snprintf(rtfile, sizeof(rtfile), "%s/state/runtime", moddir);

    read_boot_id();

    signal(SIGTERM, on_stop_signal);
    signal(SIGINT,  on_stop_signal);
    signal(SIGHUP,  on_stop_signal);

    /* Single-instance lock (D-47): flock is authoritative; the pidfile stays for tooling. */
    char lockfile[256];
    snprintf(lockfile, sizeof(lockfile), "%s/state/daemon.lock", moddir);
    int lockfd = acquire_instance_lock(lockfile);
    if (lockfd < 0) {
        daemon_log("daemon: another instance holds the lock, exiting");
        return 0;
    }

    FILE *pf = fopen(pidfile, "w");
    if (pf) {
        fprintf(pf, "%d\n", (int)getpid());
        fclose(pf);
    }
    mkdir(PERSIST_DIR, 0755);

    /* Confine daemon itself to Little core 0-1 with low priority */
    pin_pid(getpid(), "0,1");
    if (nice(10) == -1 && errno != 0) { /* non-fatal */ }

    /* Clear any stale bypass on startup and prove the write landed (D-38). */
    if (apply_charge_bypass("0") != 0) {
        daemon_log("startup: WARN battery/disable=0 not verified (guard may be degraded)");
    }

    char last_eff[32] = "";
    char last_key[128] = "";
    int thermal_throttled = 0, thermal_bypass = 0, limit_hold = 0, unplug_ticks = 0;
    int bypass_fail = 0, applied_once = 0, thermal_degraded_logged = 0;
    int hold_ticks = 0, actuator_checked = 0, actuator_ok = 0, last_cap = -1;
    int cap_suspect = 0, cap_suspect_logged = 0, soc_suspect_ticks = 0, soc_resets = 0;
    int advisory_logged = 0;
    time_t last_soc_reset = 0;
    ChargeState previous_state = ST_IDLE;
    int last_throttling = -1;           /* -1 = unknown (first pass) */
    unsigned int tick = 0;

    daemon_log("pg_ctl " PG_VERSION " native C hybrid daemon started (zero-fork, zero-JVM mode)");

    while (!g_stop) {
        int awake = is_screen_awake();

        /*
         * When screen is OFF/AOD: check backlight/state every 1s (1 syscall = 2us) for instant wake boost,
         * but only run full status check every 5 ticks unless screen just woke up.
         */
        if (!awake && strcmp(last_eff, "sleep") == 0) {
            sleep(1);
            tick++;
            if (g_stop) break;
            if (is_screen_awake()) {
                awake = 1;
            } else if (tick % 5 != 0) {
                continue;
            }
        } else {
            sleep(2);
            tick++;
            if (g_stop) break;
            awake = is_screen_awake();
        }

        char mode[32] = "auto";
        if (safe_read(PROFILE_FILE, mode, sizeof(mode)) != 0 || mode[0] == '\0') {
            strcpy(mode, "auto");
        }
        int is_auto = (strcmp(mode, "auto") == 0);

        int temp = read_int(PSY "/battery/temp", 0);
        int chg  = charger_present();
        int soc  = read_int("/sys/class/thermal/thermal_zone0/temp", 0);
        int cap_now = 0, volt_uv = read_int(PSY "/battery/voltage_now", 0);
        if (read_int_ex(PSY "/battery/capacity", &cap_now) &&
            cap_voltage_consistent(cap_now, volt_uv)) {
            last_cap = cap_now;
            cap_suspect = 0;
        } else if (read_int_ex(PSY "/battery/capacity", &cap_now)) {
            cap_suspect = 1;
        }
        int cap = (last_cap >= 0) ? last_cap : 0;
        int cap_known = (last_cap >= 0) && !cap_suspect;

        /* Multi-Zone Thermal Hysteresis:
         * Battery: Trip >= 43.0C (430 deci-C), Clear <= 39.5C (395 deci-C)
         * SoC Die: Trip >= 70.0C (70000 milli-C), Clear <= 56.0C (56000 milli-C)
         */
        ThermalResult tr = thermal_decide(temp, soc, thermal_throttled);
        thermal_throttled = tr.throttled;
        if (tr.event && strcmp(tr.event, "degraded") == 0) {
            if (!thermal_degraded_logged) {
                thermal_degraded_logged = 1;
                snprintf(logmsg, sizeof(logmsg), "thermal: sensors unreadable (batt=%d soc=%d) — guard held, no bypass", temp, soc);
                daemon_log(logmsg);
            }
        } else if (tr.event) {
            thermal_degraded_logged = 0;
            snprintf(logmsg, sizeof(logmsg), "thermal: %s (batt=%d soc=%d chg=%d)",
                     strcmp(tr.event, "trip") == 0 ? "tripped" : "cleared", temp, soc, chg);
            daemon_log(logmsg);
        }
        /* Engage on trip, or if the charger is plugged in while already hot. */
        /* ---- Charge state machine (T3.6/T3.7) -------------------------------------------------
         * States: IDLE | HOLD | FULL_OVERRIDE | THERMAL_BYPASS
         * Invariant (asserted after every verified write):
         *     battery/disable == 1  <=>  state in {HOLD, THERMAL_BYPASS}
         */
        ChargeCfg cc;
        read_charge_cfg(&cc);
        char batt_status[32] = "";
        safe_read(PSY "/battery/status", batt_status, sizeof(batt_status));
        int status_full = (strcmp(batt_status, "Full") == 0);

        /* One-shot full-charge override lifecycle + expiry (T3.7). */
        int full = (access(CHARGE_FULL, F_OK) == 0);
        if (full) {
            struct stat sb;
            long age = -1;
            if (stat(CHARGE_FULL, &sb) == 0) age = (long)time(NULL) - (long)sb.st_mtime;
            if (chg == 1) unplug_ticks = 0;
            else if (unplug_ticks < 1000) unplug_ticks++;
            const char *why = override_expiry_reason(cap, status_full, age, chg, cc.resume, unplug_ticks);
            if (why) {
                unlink(CHARGE_FULL);
                full = 0;
                snprintf(logmsg, sizeof(logmsg),
                         "charge: full-charge override ended (%s, cap=%d status=%s)", why, cap, batt_status);
                daemon_log(logmsg);
                unplug_ticks = 0;
            }
        } else {
            unplug_ticks = 0;
        }

        ChargeInput cin = {
            .cc_on = cc.on && cap_known, .limit = cc.limit, .resume = cc.resume,
            .cap = cap_known ? cap : 0, .chg = chg, .thermal = (thermal_throttled && tr.measured),
            .full_override = full, .status_full = status_full, .prev = previous_state,
        };
        ChargeState state = charge_decide(&cin);

        if (state != previous_state) {
            snprintf(logmsg, sizeof(logmsg),
                     "charge: %s -> %s (cap=%d chg=%d status=%s limit=%s %d/%d)",
                     charge_state_name(previous_state), charge_state_name(state),
                     cap, chg, batt_status[0] ? batt_status : "?", cc.on ? "on" : "off",
                     cc.limit, cc.resume);
            daemon_log(logmsg);
            previous_state = state;
        }
        limit_hold = (state == ST_HOLD);
        thermal_bypass = (state == ST_THERMAL_BYPASS);

        int want_bypass = (state == ST_HOLD || state == ST_THERMAL_BYPASS);
        /* Actuator verification: with bypass held, charging must actually stop. Measured on this
         * firmware, `battery/disable=1` is accepted but ignored under USB-PD PPS — so the module
         * proves it instead of claiming it. */
        if (!cc.actuator_disable) {
            /* Advisory mode (default): compute the state, touch nothing. */
            if ((state == ST_HOLD || state == ST_THERMAL_BYPASS) && !advisory_logged) {
                advisory_logged = 1;
                snprintf(logmsg, sizeof(logmsg),
                         "charge: %s requested but actuator writes are disabled (advisory) — battery/disable untouched",
                         charge_state_name(state));
                daemon_log(logmsg);
            }
            bypass_fail = 0;
        } else if (want_bypass) {
            if (hold_ticks < 1000) hold_ticks++;
            if (!actuator_checked && hold_ticks >= 5) {
                char ast[32] = "";
                safe_read(PSY "/battery/status", ast, sizeof(ast));
                int cur = read_int(PSY "/battery/current_now", 0);
                actuator_checked = 1;
                actuator_ok = (strcmp(ast, "Charging") != 0) || (cur <= 0);
                FILE *af = fopen(PG_ACTUATOR_STATE, "w");
                if (af) {
                    fprintf(af, "%s boot=%s epoch=%ld status=%s current=%d\n",
                            actuator_ok ? "verified" : "INEFFECTIVE",
                            g_boot_id, (long)time(NULL), ast[0] ? ast : "?", cur);
                    fclose(af);
                }
                if (actuator_ok) daemon_log("charge: actuator verified (charging stopped while hold requested)");
                else daemon_log("charge: WARN actuator INEFFECTIVE — battery/disable is ignored by this firmware; protection NOT claimed");
            }
        } else {
            hold_ticks = 0;
            actuator_checked = 0;
            actuator_ok = 0;
        }

        if (cc.actuator_disable && apply_charge_bypass(want_bypass ? "1" : "0") != 0) {
            if (!bypass_fail) {
                bypass_fail = 1;
                snprintf(logmsg, sizeof(logmsg),
                         "charge: WARN bypass not verified (state=%s want=%d) — invariant broken",
                         charge_state_name(state), want_bypass);
                daemon_log(logmsg);
            }
        } else if (bypass_fail) {
            bypass_fail = 0;
            daemon_log("charge: bypass write verified again");
        }

        const char *eff = mode;
        if (!is_auto) {
            last_eff[0] = '\0';
            if (tick % 300 == 0) apply_hw_profile(mode, 1, NULL);  /* heal caps/gpu only; contested nodes are not in a caps-only profile */
        } else {
            if (thermal_throttled)  eff = "battery";
            else if (!awake)        eff = "sleep";
            else if (chg == 1)      eff = "performance";
            else                    eff = "balanced";

            if (strcmp(eff, last_eff) != 0) {
                int applied = 0;
                apply_hw_profile(eff, 0, &applied);
                snprintf(logmsg, sizeof(logmsg), "auto: %s -> %s (awake=%d chg=%d temp=%d soc=%d cap=%d)",
                         last_eff[0] ? last_eff : "init", eff, awake, chg, temp, soc, cap);
                daemon_log(logmsg);
                copy_str(last_eff, sizeof(last_eff), eff);
            } else if (tick % 300 == 0) {
                /* Heal caps/GPU every ~10 min. Contested nodes are NOT re-asserted while awake. */
                apply_hw_profile(eff, 1, NULL);
            }
        }

        if (!applied_once) { mark_applied(); applied_once = 1; }
        if (cap_suspect) {
            soc_suspect_ticks++;
            if (!cap_suspect_logged) {
                cap_suspect_logged = 1;
                snprintf(logmsg, sizeof(logmsg),
                         "soc: gauge inconsistent (capacity=%d%% voltage=%dmV) — limit inactive",
                         cap_now, volt_uv / 1000);
                daemon_log(logmsg);
            }
            /* Recovery is measured, not guessed: writing 1 to battery/reset re-initialises the
             * MTK fuel gauge (observed 50%% -> 94%% on a pack at 4.23 V). Rate-limited hard. */
            time_t now = time(NULL);
            if (soc_suspect_ticks >= 2 && soc_resets < 4 &&
                (last_soc_reset == 0 || now - last_soc_reset > 1800)) {
                if (write_if_diff(PSY "/battery/reset", "1") != 1) {
                    last_soc_reset = now;
                    soc_resets++;
                    snprintf(logmsg, sizeof(logmsg), "soc: gauge re-init requested (reset=1, attempt %d)", soc_resets);
                    daemon_log(logmsg);
                }
            }
        } else {
            if (cap_suspect_logged) {
                cap_suspect_logged = 0;
                daemon_log("soc: gauge consistent again, limit active");
            }
            soc_suspect_ticks = 0;
        }

        /* State-scoped control (D1/M15): on leaving a throttling profile, release the contested
         * nodes once, using the values captured in the baseline. No re-assertion afterwards. */
        int throttling = (strcmp(eff, "sleep") == 0 || strcmp(eff, "battery") == 0);
        if (last_throttling == 1 && !throttling) {
            int rel = release_contested();
            snprintf(logmsg, sizeof(logmsg), "control: released contested nodes on exit from throttling (%d/6)", rel);
            daemon_log(logmsg);
        }
        last_throttling = throttling;

        /* Publish state: only on change, plus a periodic refresh of battery/temp numbers. */
        char key[128];
        snprintf(key, sizeof(key), "%s|%s|%d|%d|%d|%d|%d|%d|%d",
                 mode, eff, chg, limit_hold, full, thermal_throttled, thermal_bypass, cc.on, cc.limit);
        if (strcmp(key, last_key) != 0 || tick % 300 == 0) {
            copy_str(last_key, sizeof(last_key), key);
            FILE *rf = fopen(rtfile, "w");
            if (rf) {
                fprintf(rf, "mode=%s eff=%s hold=%d full=%d thermal=%d bypass=%d awake=%d\n",
                        mode, eff, limit_hold, full, thermal_throttled, thermal_bypass, awake);
                fclose(rf);
            }
            char lim[48], desc[320];
            if (!cc.on) snprintf(lim, sizeof(lim), "limit off");
            else snprintf(lim, sizeof(lim), "limit %d/%d%% (advisory)%s", cc.limit, cc.resume,
                          full ? " (full once)" : limit_hold ? " [holding]" : "");
            snprintf(desc, sizeof(desc),
                     "%s %s%s | %d%% %d.%dC%s | %s | %s | Action = menu",
                     is_auto ? "auto:" : "manual:", eff,
                     awake ? "" : " (sleep)",
                     cap, temp / 10, abs(temp % 10),
                     chg ? ((thermal_bypass || limit_hold) ? " plugged (paused)" : " charging") : "",
                     lim, thermal_throttled ? "THERMAL THROTTLE" : "thermal ok");
            set_description(moddir, desc);
        }
    }

    /* Shutdown contract (D-37): never leave the charger cut off on exit. */
    int rel = apply_charge_bypass("0");
    unlink(pidfile);
    if (rel != 0) daemon_log("shutdown: WARN battery/disable=0 not verified");
    else          daemon_log("shutdown: bypass released, pidfile removed");
    return 0;
}

/* Baseline provenance (T1.4/T1.5): valid only when CPU keys were actually captured. */
static void print_baseline_state(void) {
    FILE *f = fopen(PERSIST_DIR "/orig.conf", "r");
    if (!f) { printf("baseline=missing "); return; }
    char line[160], boot[48] = "";
    int has_cpu_up = 0;
    while (fgets(line, sizeof(line), f)) {
        if (strncmp(line, "cpu_up=", 7) == 0) has_cpu_up = 1;
        if (strncmp(line, "snapshot_boot=", 14) == 0) copy_str(boot, sizeof(boot), line + 14);
    }
    fclose(f);
    for (char *p = boot; *p; p++) if (*p == '\n' || *p == '\r') { *p = '\0'; break; }
    printf("baseline=%s%s%s ", has_cpu_up ? "valid" : "INCOMPLETE",
           boot[0] ? " boot=" : "", boot);
}

/* Actuator verdict written by the daemon after verifying that charging actually stopped. */
static void print_actuator_state(void) {
    char buf[96] = "";
    ChargeCfg cc; read_charge_cfg(&cc);
    if (!cc.actuator_disable) { printf("actuator=disabled(advisory,no-write)"); return; }
    if (safe_read(PG_ACTUATOR_STATE, buf, sizeof(buf)) != 0) { printf("actuator=unproven"); return; }
    if (strncmp(buf, "verified", 8) == 0) printf("actuator=verified(%s)", buf);
    else printf("actuator=INEFFECTIVE(%s)", buf);
}

/* Doze status comes from the verified-apply marker written by common.sh (no JVM in status). */
static void print_doze_state(void) {
    char buf[64] = "";
    if (safe_read(PG_DOZE_STATE, buf, sizeof(buf)) != 0) { printf("doze=unknown"); return; }
    if (strncmp(buf, "verified", 8) == 0) printf("doze=on(%s)", buf);
    else printf("doze=off(%s)", buf);
}

static int cmd_status(const char *moddir) {
    char mode[32] = "auto", rt[256] = "", rtfile[256], eff[32], v[16];
    safe_read(PROFILE_FILE, mode, sizeof(mode));
    snprintf(rtfile, sizeof(rtfile), "%s/state/runtime", moddir);
    safe_read(rtfile, rt, sizeof(rt));
    kv_get(rt, "eff", eff, sizeof(eff));
    if (!eff[0] || strcmp(mode, "auto") != 0) copy_str(eff, sizeof(eff), mode);

    int temp = read_int(PSY "/battery/temp", 0);
    int soc = read_int("/sys/class/thermal/thermal_zone0/temp", 0);
    ChargeCfg cc;
    read_charge_cfg(&cc);

    printf("PowerGuard %s\n", PG_VERSION);
    int awake = is_screen_awake();
    printf("mode=%s effective=%s screen=%s src=%s\n", mode, eff, awake ? "on" : "off", g_screen_src);
    printf("control=%s\n", profile_throttling(eff)
           ? "throttling (owns sugov+cpuset: they hold in this state)"
           : "caps-only (sugov+cpuset owned by vendor perf HAL / system_server)");
    printf("battery=%d%% temp=%d.%dC soc=%d.%dC charger=%d bypass(disable)=%d\n",
           read_int(PSY "/battery/capacity", -1), temp / 10, abs(temp % 10),
           soc / 1000, abs((soc % 1000) / 100), charger_present(), read_int(BYPASS, -1));
    print_baseline_state();
    print_doze_state();
    print_actuator_state();
    printf("\n");
    printf("note: charge limit is advisory on this firmware — see actuator= above\n");
    printf("charge: limit=%s %d/%d ADVISORY full_once=%d", cc.on ? "on" : "off", cc.limit, cc.resume,
           access(CHARGE_FULL, F_OK) == 0);
    kv_get(rt, "hold", v, sizeof(v));    printf(" hold=%s", v[0] ? v : "?");
    kv_get(rt, "thermal", v, sizeof(v)); printf(" thermal=%s", v[0] ? v : "?");
    printf("%s\n", rt[0] ? "" : "  (daemon runtime state missing: daemon not running?)");
    drift_report(eff);
    return 0;
}

static void print_usage(const char *prog) {
    fprintf(stderr, "Usage: %s <cmd> [args...]\n"
                    "Commands:\n"
                    "  action [cycle|full|limit|drift|status|<profile>]  Run KSU action cockpit / dispatch\n"
                    "  status [moddir]          Human status + drift report\n"
                    "  drift <profile>          Want-vs-live report for a profile table\n"
                    "  w <path> <val>           Write value to sysfs/proc node\n"
                    "  r <path>                 Read and print value\n"
                    "  apply_hw <mode>          Apply full HW profile (sleep|battery|balanced|performance)\n"
                    "  apply_cpu <up> <down>    Apply CPU sugov_ext rate limits\n"
                    "  apply_cpu_caps <p0> <p6> Apply CPU scaling_max_freq caps (kHz)\n"
                    "  apply_cpusets <bg> <sys> Apply cpusets for background & sys-bg\n"
                    "  charge_bypass <0|1>      Control battery charge bypass (disable charging)\n"
                    "  release                  Release sugov+cpuset to baseline (recovery)\n"
                    "  soc_fix                  Re-initialise the fuel gauge (battery/reset=1)\n"
                    "  apply_gpu <khz>          Apply GPU cust upbound freq\n"
                    "  apply_io <kb>            Apply read_ahead_kb to /sys/block/sd*\n"
                    "  apply_vm <exp> <wb> <ratio> <swap> Apply VM tunables\n"
                    "  snapshot_hw <file>       Capture per-boot hardware baseline\n"
                    "  pin <pid> <cores>        Pin process to specific CPU cores (e.g. 6,7)\n"
                    "  poll_status              Fast probe of battery/temp, usb/online, soc_temp, screen\n"
                    "  metrics                  Detailed single-line telemetry snapshot\n"
                    "  daemon <moddir>          Run native C zero-overhead auto daemon\n",
                    prog);
}

#ifndef PG_NO_MAIN
int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    const char *cmd = argv[1];

    if (strcmp(cmd, "action") == 0) {
        const char *moddir = (argc >= 4) ? argv[argc - 1] : DEFAULT_MOD;
        return cmd_action(argc, argv, moddir);
    } else if (strcmp(cmd, "status") == 0) {
        return cmd_status((argc >= 3) ? argv[2] : DEFAULT_MOD);
    } else if (strcmp(cmd, "drift") == 0) {
        if (argc < 3) return 1;
        drift_report(argv[2]);
        return 0;
    } else if (strcmp(cmd, "cycle") == 0) {
        return cycle_profile();
    } else if (strcmp(cmd, "full") == 0 || strcmp(cmd, "charge_full") == 0) {
        return toggle_full_charge();
    } else if (strcmp(cmd, "limit") == 0) {
        return toggle_charge_limit((argc >= 3) ? argv[2] : NULL);
    } else if (strcmp(cmd, "w") == 0) {
        if (argc < 4) return 1;
        return safe_write(argv[2], argv[3]);
    } else if (strcmp(cmd, "r") == 0) {
        if (argc < 3) return 1;
        char buf[256];
        if (safe_read(argv[2], buf, sizeof(buf)) == 0) {
            printf("%s\n", buf);
            return 0;
        }
        return 1;
    } else if (strcmp(cmd, "apply_hw") == 0) {
        if (argc < 3) return 1;
        int applied = 0;
        int rc = apply_hw_profile(argv[2], 0, &applied);
        int total = count_nodes(argv[2], 0);
        printf("apply_hw %s: %d/%d nodes%s\n", argv[2], applied, total,
               applied == total ? "" : " (WARN rejected nodes)");
        return rc;
    } else if (strcmp(cmd, "apply_cpu") == 0) {
        if (argc < 4) return 1;
        apply_cpu(argv[2], argv[3]);
        return 0;
    } else if (strcmp(cmd, "apply_cpu_caps") == 0) {
        if (argc < 4) return 1;
        apply_cpu_caps(argv[2], argv[3]);
        return 0;
    } else if (strcmp(cmd, "apply_cpusets") == 0) {
        if (argc < 4) return 1;
        apply_cpusets(argv[2], argv[3]);
        return 0;
    } else if (strcmp(cmd, "soc_fix") == 0) {
        char b[32] = "";
        safe_read(PSY "/battery/capacity", b, sizeof(b));
        printf("soc_fix: capacity before = %s%%\n", b[0] ? b : "?");
        if (write_if_diff(PSY "/battery/reset", "1") == 1) {
            fprintf(stderr, "soc_fix: battery/reset not writable\n");
            return 1;
        }
        sleep(4);
        b[0] = '\0';
        safe_read(PSY "/battery/capacity", b, sizeof(b));
        printf("soc_fix: capacity after  = %s%%\n", b[0] ? b : "?");
        return 0;
    } else if (strcmp(cmd, "release") == 0) {
        int rel = release_contested();
        printf("release: contested nodes restored (%d/6)\n", rel);
        return rel == 6 ? 0 : 1;
    } else if (strcmp(cmd, "charge_bypass") == 0) {
        if (argc < 3) return 1;
        return apply_charge_bypass(argv[2]);
        return 0;
    } else if (strcmp(cmd, "apply_gpu") == 0) {
        if (argc < 3) return 1;
        apply_gpu(argv[2]);
        return 0;
    } else if (strcmp(cmd, "apply_io") == 0) {
        if (argc < 3) return 1;
        apply_io(argv[2]);
        return 0;
    } else if (strcmp(cmd, "apply_vm") == 0) {
        if (argc < 6) return 1;
        apply_vm(argv[2], argv[3], argv[4], argv[5]);
        return 0;
    } else if (strcmp(cmd, "snapshot_hw") == 0) {
        if (argc < 3) return 1;
        return snapshot_hw(argv[2]);
    } else if (strcmp(cmd, "pin") == 0) {
        if (argc < 4) return 1;
        pid_t pid = (pid_t)atoi(argv[2]);
        return pin_pid(pid, argv[3]);
    } else if (strcmp(cmd, "poll_status") == 0) {
        char temp[32] = "0", chg[32] = "0", soc[32] = "0";
        safe_read(PSY "/battery/temp", temp, sizeof(temp));
        safe_read(PSY "/usb/online", chg, sizeof(chg));
        safe_read("/sys/class/thermal/thermal_zone0/temp", soc, sizeof(soc));
        const char *disp = is_screen_awake() ? "On" : "Off";
        printf("TEMP=%s CHG=%s SOC=%s DISP=%s\n", temp, chg, soc, disp);
        return 0;
    } else if (strcmp(cmd, "metrics") == 0) {
        char temp[32] = "0", chg[32] = "0", soc[32] = "0", batt[32] = "0", gpu[32] = "0";
        char cpu0[32] = "0", cpu6[32] = "0";
        safe_read(PSY "/battery/temp", temp, sizeof(temp));
        safe_read(PSY "/usb/online", chg, sizeof(chg));
        safe_read("/sys/class/thermal/thermal_zone0/temp", soc, sizeof(soc));
        safe_read(PSY "/battery/capacity", batt, sizeof(batt));
        safe_read(GPU_UB, gpu, sizeof(gpu));
        safe_read(CPUF "/policy0/scaling_cur_freq", cpu0, sizeof(cpu0));
        safe_read(CPUF "/policy6/scaling_cur_freq", cpu6, sizeof(cpu6));
        printf("TEMP=%s CHG=%s SOC=%s BATT=%s GPU=%s CPU0=%s CPU6=%s AWAKE=%d\n",
               temp, chg, soc, batt, gpu, cpu0, cpu6, is_screen_awake());
        return 0;
    } else if (strcmp(cmd, "daemon") == 0) {
        return run_daemon((argc >= 3) ? argv[2] : DEFAULT_MOD);
    }

    print_usage(argv[0]);
    return 1;
}
#endif /* PG_NO_MAIN */
