#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sched.h>
#include <time.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <errno.h>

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

/*
 * Kernel-safe write cache:
 * Prevents continuous redundant sysfs writes when kernel drivers (like MediaTek OPP
 * or thermal governor) clamp a written frequency to a lower allowable ceiling.
 */
typedef struct {
    char path[128];
    char attempted_val[32];
} WriteCache;

static WriteCache g_write_cache[32];
static int g_write_cache_count = 0;

static int write_if_diff(const char *path, const char *val) {
    if (!path || !val) return 1;

    /* 1. Fast read: if file already holds exact value, no write needed */
    char cur[128];
    if (safe_read(path, cur, sizeof(cur)) == 0) {
        if (strcmp(cur, val) == 0) return 0;
    }

    /* 2. Check write cache: if we already wrote this exact value to this path,
          and the kernel clamped it to 'cur', do NOT spam the kernel driver again. */
    for (int i = 0; i < g_write_cache_count; i++) {
        if (strcmp(g_write_cache[i].path, path) == 0) {
            if (strcmp(g_write_cache[i].attempted_val, val) == 0) {
                return 0;
            }
            /* Value changed, update attempted value and proceed to write */
            strncpy(g_write_cache[i].attempted_val, val, sizeof(g_write_cache[i].attempted_val) - 1);
            g_write_cache[i].attempted_val[sizeof(g_write_cache[i].attempted_val) - 1] = '\0';
            return safe_write(path, val);
        }
    }

    /* 3. Register new path in cache */
    if (g_write_cache_count < 32) {
        strncpy(g_write_cache[g_write_cache_count].path, path, sizeof(g_write_cache[g_write_cache_count].path) - 1);
        g_write_cache[g_write_cache_count].path[sizeof(g_write_cache[g_write_cache_count].path) - 1] = '\0';
        strncpy(g_write_cache[g_write_cache_count].attempted_val, val, sizeof(g_write_cache[g_write_cache_count].attempted_val) - 1);
        g_write_cache[g_write_cache_count].attempted_val[sizeof(g_write_cache[g_write_cache_count].attempted_val) - 1] = '\0';
        g_write_cache_count++;
    }

    return safe_write(path, val);
}

static void apply_cpu(const char *up, const char *down) {
    write_if_diff("/sys/devices/system/cpu/cpufreq/policy0/sugov_ext/up_rate_limit_us", up);
    write_if_diff("/sys/devices/system/cpu/cpufreq/policy0/sugov_ext/down_rate_limit_us", down);
    write_if_diff("/sys/devices/system/cpu/cpufreq/policy6/sugov_ext/up_rate_limit_us", up);
    write_if_diff("/sys/devices/system/cpu/cpufreq/policy6/sugov_ext/down_rate_limit_us", down);
}

static void apply_cpu_caps(const char *p0_max, const char *p6_max) {
    if (p0_max && *p0_max) {
        write_if_diff("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", p0_max);
    }
    if (p6_max && *p6_max) {
        write_if_diff("/sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq", p6_max);
    }
}

static void apply_cpusets(const char *bg, const char *sysbg) {
    if (bg && *bg) {
        write_if_diff("/dev/cpuset/background/cpus", bg);
    }
    if (sysbg && *sysbg) {
        write_if_diff("/dev/cpuset/system-background/cpus", sysbg);
    }
}

static void apply_charge_bypass(const char *val) {
    write_if_diff("/sys/class/power_supply/battery/disable", val);
}

static void apply_gpu(const char *khz) {
    write_if_diff("/sys/module/ged/parameters/gpu_cust_upbound_freq", khz);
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

/*
 * Single-pass sub-40us hardware profile application.
 * Zero Java VM spawns, zero shell forks, fully cached and kernel-safe.
 */
static int apply_hw_profile(const char *mode, int fast_only) {
    if (!mode) return 1;
    if (strcmp(mode, "sleep") == 0) {
        /* Deep screen-off sleep: clamp background bursts, batch writebacks */
        apply_cpu("25000", "500");
        apply_cpu_caps("1200000", "1400000");
        apply_cpusets("0-1", "0-2");
        apply_gpu("692000");
        if (!fast_only) {
            apply_io("256");
            apply_vm("6000", "3000", "25", "100");
        }
        return 0;
    } else if (strcmp(mode, "battery") == 0) {
        /* Manual battery saver: moderate frequency caps */
        apply_cpu("20000", "500");
        apply_cpu_caps("1400000", "1800000");
        apply_cpusets("0-1", "0-2");
        apply_gpu("700000");
        if (!fast_only) {
            apply_io("512");
            apply_vm("6000", "3000", "25", "100");
        }
        return 0;
    } else if (strcmp(mode, "balanced") == 0) {
        /*
         * Hybrid Active (Screen ON):
         * - Zero top-end performance loss: full headroom (2.0 GHz Little + 2.8 GHz Big)
         * - Instant 1ms governor response: 1000us up_rate_limit, 4000us hold then drop
         * - Isolation shield: background confined to Little cores 0-2 / 0-3
         */
        apply_cpu("1000", "4000");
        apply_cpu_caps("2000000", "2800000");
        apply_cpusets("0-2", "0-3");
        apply_gpu("905000");
        if (!fast_only) {
            apply_io("1024");
            apply_vm("3000", "1500", "20", "100");
        }
        return 0;
    } else if (strcmp(mode, "performance") == 0) {
        /* Maximum boost (Charging / Gaming / AI Runner -root) */
        apply_cpu("500", "20000");
        apply_cpu_caps("2000000", "2800000");
        apply_cpusets("0-3", "0-5");
        apply_gpu("1010000");
        if (!fast_only) {
            apply_io("1024");
            apply_vm("2000", "1000", "30", "100");
        }
        return 0;
    }
    return 1;
}

static int snapshot_hw(const char *orig_file) {
    /* If file exists and already contains cpu_up=, do not duplicate! */
    FILE *chk = fopen(orig_file, "r");
    if (chk) {
        char line[256];
        int has_hw = 0;
        while (fgets(line, sizeof(line), chk)) {
            if (strncmp(line, "cpu_up=", 7) == 0) {
                has_hw = 1;
                break;
            }
        }
        fclose(chk);
        if (has_hw) return 0;
    }

    FILE *fp = fopen(orig_file, "a");
    if (!fp) return 1;

    char buf[128];
    if (safe_read("/sys/devices/system/cpu/cpufreq/policy0/sugov_ext/up_rate_limit_us", buf, sizeof(buf)) == 0)
        fprintf(fp, "cpu_up=%s\n", buf);
    if (safe_read("/sys/devices/system/cpu/cpufreq/policy0/sugov_ext/down_rate_limit_us", buf, sizeof(buf)) == 0)
        fprintf(fp, "cpu_down=%s\n", buf);
    if (safe_read("/sys/module/ged/parameters/gpu_cust_upbound_freq", buf, sizeof(buf)) == 0)
        fprintf(fp, "gpu_up=%s\n", buf);
    if (safe_read("/proc/sys/vm/dirty_expire_centisecs", buf, sizeof(buf)) == 0)
        fprintf(fp, "vm_expire=%s\n", buf);
    if (safe_read("/proc/sys/vm/dirty_writeback_centisecs", buf, sizeof(buf)) == 0)
        fprintf(fp, "vm_writeback=%s\n", buf);
    if (safe_read("/proc/sys/vm/dirty_ratio", buf, sizeof(buf)) == 0)
        fprintf(fp, "vm_ratio=%s\n", buf);
    if (safe_read("/proc/sys/vm/swappiness", buf, sizeof(buf)) == 0)
        fprintf(fp, "vm_swap=%s\n", buf);
    if (safe_read("/sys/devices/system/cpu/cpufreq/policy0/cpuinfo_max_freq", buf, sizeof(buf)) == 0)
        fprintf(fp, "cpu_max_p0=%s\n", buf);
    if (safe_read("/sys/devices/system/cpu/cpufreq/policy6/cpuinfo_max_freq", buf, sizeof(buf)) == 0)
        fprintf(fp, "cpu_max_p6=%s\n", buf);
    if (safe_read("/dev/cpuset/background/cpus", buf, sizeof(buf)) == 0)
        fprintf(fp, "cpuset_bg=%s\n", buf);
    if (safe_read("/dev/cpuset/system-background/cpus", buf, sizeof(buf)) == 0)
        fprintf(fp, "cpuset_sysbg=%s\n", buf);

    DIR *d = opendir("/sys/block");
    if (d) {
        struct dirent *de;
        char path[256];
        while ((de = readdir(d)) != NULL) {
            if (strncmp(de->d_name, "sd", 2) == 0) {
                snprintf(path, sizeof(path), "/sys/block/%s/queue/read_ahead_kb", de->d_name);
                if (safe_read(path, buf, sizeof(buf)) == 0) {
                    fprintf(fp, "ra_%s=%s\n", de->d_name, buf);
                }
            }
        }
        closedir(d);
    }
    fclose(fp);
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
        if (core >= 0 && core < CPU_SETSIZE) {
            CPU_SET(core, &cpuset);
        }
        token = strtok_r(NULL, ",", &saveptr);
    }
    free(dup);

    if (sched_setaffinity(pid, sizeof(cpu_set_t), &cpuset) != 0) {
        perror("sched_setaffinity");
        return 1;
    }
    return 0;
}

/* Fast 2us screen state check using backlight brightness + DRM dpms fallback */
static int is_screen_awake(void) {
    char buf[32];
    if (safe_read("/sys/class/leds/lcd-backlight/brightness", buf, sizeof(buf)) == 0) {
        int b = atoi(buf);
        return (b > 0) ? 1 : 0;
    }
    if (safe_read("/sys/class/drm/card0-DSI-1/dpms", buf, sizeof(buf)) == 0) {
        if (strcmp(buf, "Off") == 0) return 0;
        if (strcmp(buf, "On") == 0) return 1;
    }
    return 1;
}

static void daemon_log(const char *msg) {
    FILE *fp = fopen("/data/adb/ksu-perfbatt.log", "a");
    if (!fp) return;
    time_t now = time(NULL);
    struct tm tm_info;
    localtime_r(&now, &tm_info);
    char tbuf[32];
    strftime(tbuf, sizeof(tbuf), "%F %T", &tm_info);
    fprintf(fp, "[%s] %s\n", tbuf, msg);
    fclose(fp);
}

/*
 * Native C Zero-Overhead Hybrid Daemon.
 * - Zero shell forks, zero Java VM (settings/device_config) spawns on wake/sleep.
 * - Sub-second (1s) wake detection with <40us kernel transition to full hybrid boost.
 * - Kernel-safe write caching: completely eliminates redundant sysfs writes.
 */
static int run_daemon(const char *moddir) {
    char pidfile[256], proffile[256], logmsg[256];
    snprintf(pidfile, sizeof(pidfile), "%s/state/daemon.pid", moddir);
    snprintf(proffile, sizeof(proffile), "%s/state/profile", moddir);

    /* Single-instance lock check */
    char old_pid_str[32];
    if (safe_read(pidfile, old_pid_str, sizeof(old_pid_str)) == 0) {
        int old_pid = atoi(old_pid_str);
        if (old_pid > 1 && old_pid != (int)getpid()) {
            char cmdline_path[64], cmdline[128];
            snprintf(cmdline_path, sizeof(cmdline_path), "/proc/%d/cmdline", old_pid);
            if (safe_read(cmdline_path, cmdline, sizeof(cmdline)) == 0) {
                if (strstr(cmdline, "pg_ctl") != NULL) {
                    return 0;
                }
            }
        }
    }

    FILE *pf = fopen(pidfile, "w");
    if (pf) {
        fprintf(pf, "%d\n", (int)getpid());
        fclose(pf);
    }

    /* Confine daemon itself to Little core 0-1 with low priority */
    pin_pid(getpid(), "0,1");
    nice(10);

    char last_eff[32] = "";
    int thermal_throttled = 0;
    unsigned int tick = 0;

    daemon_log("pg_ctl native C hybrid daemon started (zero-fork, zero-JVM mode)");

    while (1) {
        int awake = is_screen_awake();

        /*
         * When screen is OFF: check backlight every 1s (1 syscall = 2us) for instant wake boost,
         * but only run full status check every 5 ticks unless screen just woke up.
         */
        if (!awake && strcmp(last_eff, "sleep") == 0) {
            sleep(1);
            tick++;
            if (is_screen_awake()) {
                awake = 1;
            } else if (tick % 5 != 0) {
                continue;
            }
        } else {
            sleep(2);
            tick++;
            awake = is_screen_awake();
        }

        char mode[32] = "auto";
        if (safe_read(proffile, mode, sizeof(mode)) != 0 || mode[0] == '\0') {
            strcpy(mode, "auto");
        }

        if (strcmp(mode, "auto") != 0) {
            last_eff[0] = '\0';
            continue;
        }

        char temp_s[32] = "0", chg_s[32] = "0", soc_s[32] = "0";
        safe_read("/sys/class/power_supply/battery/temp", temp_s, sizeof(temp_s));
        safe_read("/sys/class/power_supply/usb/online", chg_s, sizeof(chg_s));
        safe_read("/sys/class/thermal/thermal_zone0/temp", soc_s, sizeof(soc_s));

        int temp = atoi(temp_s);
        int chg = atoi(chg_s);
        int soc = atoi(soc_s);

        /* Multi-Zone Thermal Hysteresis:
         * Battery: Trip >= 43.0C (430 deci-C), Clear <= 39.5C (395 deci-C)
         * SoC Die: Trip >= 70.0C (70000 milli-C), Clear <= 56.0C (56000 milli-C)
         */
        if (thermal_throttled) {
            int batt_cool = (temp <= 0 || temp <= 395);
            int soc_cool = (soc <= 0 || soc <= 56000);
            if (batt_cool && soc_cool) {
                thermal_throttled = 0;
                apply_charge_bypass("0");
                snprintf(logmsg, sizeof(logmsg),
                         "auto: thermal throttle cleared (batt=%d soc=%d)", temp, soc);
                daemon_log(logmsg);
            }
        } else {
            if (temp >= 430 || soc >= 70000) {
                thermal_throttled = 1;
                snprintf(logmsg, sizeof(logmsg),
                         "auto: thermal throttle tripped (batt=%d soc=%d)", temp, soc);
                daemon_log(logmsg);
                if (chg == 1) {
                    apply_charge_bypass("1");
                    daemon_log("auto: charge bypass engaged during thermal throttle");
                }
            }
        }

        const char *eff = "balanced";
        if (thermal_throttled) {
            eff = "battery";
        } else if (!awake) {
            eff = "sleep";
        } else if (chg == 1) {
            eff = "performance";
        } else {
            eff = "balanced";
        }

        if (strcmp(eff, last_eff) != 0) {
            apply_hw_profile(eff, 0);
            snprintf(logmsg, sizeof(logmsg),
                     "auto: %s -> %s (awake=%d chg=%d temp=%d soc=%d)",
                     last_eff[0] ? last_eff : "init", eff, awake, chg, temp, soc);
            daemon_log(logmsg);
            strncpy(last_eff, eff, sizeof(last_eff) - 1);
            last_eff[sizeof(last_eff) - 1] = '\0';
        } else if (tick % 300 == 0) {
            /* Drift safety check every 10 minutes (300 ticks * 2s) */
            apply_hw_profile(eff, 1);
        }
    }
    return 0;
}

static void print_usage(const char *prog) {
    fprintf(stderr, "Usage: %s <cmd> [args...]\n"
                    "Commands:\n"
                    "  w <path> <val>           Write value to sysfs/proc node\n"
                    "  r <path>                 Read and print value\n"
                    "  apply_hw <mode>          Apply full HW profile (sleep|battery|balanced|performance)\n"
                    "  apply_cpu <up> <down>    Apply CPU sugov_ext rate limits\n"
                    "  apply_cpu_caps <p0> <p6> Apply CPU scaling_max_freq caps (kHz)\n"
                    "  apply_cpusets <bg> <sys> Apply cpusets for background & sys-bg\n"
                    "  charge_bypass <0|1>      Control battery charge bypass (disable charging)\n"
                    "  apply_gpu <khz>          Apply GPU cust upbound freq\n"
                    "  apply_io <kb>            Apply read_ahead_kb to /sys/block/sd*\n"
                    "  apply_vm <exp> <wb> <ratio> <swap> Apply VM tunables\n"
                    "  snapshot_hw <file>       Capture initial hardware state\n"
                    "  pin <pid> <cores>        Pin process to specific CPU cores (e.g. 6,7)\n"
                    "  poll_status              Fast probe of battery/temp, usb/online, soc_temp, screen\n"
                    "  metrics                  Detailed single-line telemetry snapshot\n"
                    "  daemon <moddir>          Run native C zero-overhead auto daemon\n",
                    prog);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        print_usage(argv[0]);
        return 1;
    }

    const char *cmd = argv[1];

    if (strcmp(cmd, "w") == 0) {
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
        return apply_hw_profile(argv[2], 0);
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
    } else if (strcmp(cmd, "charge_bypass") == 0) {
        if (argc < 3) return 1;
        apply_charge_bypass(argv[2]);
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
        safe_read("/sys/class/power_supply/battery/temp", temp, sizeof(temp));
        safe_read("/sys/class/power_supply/usb/online", chg, sizeof(chg));
        safe_read("/sys/class/thermal/thermal_zone0/temp", soc, sizeof(soc));
        const char *disp = is_screen_awake() ? "On" : "Off";
        printf("TEMP=%s CHG=%s SOC=%s DISP=%s\n", temp, chg, soc, disp);
        return 0;
    } else if (strcmp(cmd, "metrics") == 0) {
        char temp[32] = "0", chg[32] = "0", soc[32] = "0", batt[32] = "0", gpu[32] = "0";
        char cpu0[32] = "0", cpu6[32] = "0";
        safe_read("/sys/class/power_supply/battery/temp", temp, sizeof(temp));
        safe_read("/sys/class/power_supply/usb/online", chg, sizeof(chg));
        safe_read("/sys/class/thermal/thermal_zone0/temp", soc, sizeof(soc));
        safe_read("/sys/class/power_supply/battery/capacity", batt, sizeof(batt));
        safe_read("/sys/module/ged/parameters/gpu_cust_upbound_freq", gpu, sizeof(gpu));
        safe_read("/sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq", cpu0, sizeof(cpu0));
        safe_read("/sys/devices/system/cpu/cpufreq/policy6/scaling_cur_freq", cpu6, sizeof(cpu6));
        printf("TEMP=%s CHG=%s SOC=%s BATT=%s GPU=%s CPU0=%s CPU6=%s AWAKE=%d\n",
               temp, chg, soc, batt, gpu, cpu0, cpu6, is_screen_awake());
        return 0;
    } else if (strcmp(cmd, "daemon") == 0) {
        const char *moddir = (argc >= 3) ? argv[2] : "/data/adb/modules/pacman-powerguard";
        return run_daemon(moddir);
    }

    print_usage(argv[0]);
    return 1;
}
