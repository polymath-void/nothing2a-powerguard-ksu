#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <dirent.h>
#include <sched.h>
#include <sys/types.h>
#include <sys/stat.h>
#include <errno.h>

static int safe_write(const char *path, const char *val) {
    if (!path || !val) return 1;
    int fd = open(path, O_WRONLY);
    if (fd < 0) return 1;
    size_t len = strlen(val);
    ssize_t ret = write(fd, val, len);
    close(fd);
    return (ret == (ssize_t)len) ? 0 : 1;
}

static int safe_read(const char *path, char *buf, size_t max_len) {
    if (!path || !buf || max_len == 0) return 1;
    int fd = open(path, O_RDONLY);
    if (fd < 0) return 1;
    ssize_t ret = read(fd, buf, max_len - 1);
    close(fd);
    if (ret <= 0) return 1;
    buf[ret] = '\0';
    // trim whitespace / newline
    while (ret > 0 && (buf[ret - 1] == '\n' || buf[ret - 1] == '\r' || buf[ret - 1] == ' ')) {
        buf[--ret] = '\0';
    }
    return 0;
}

static void apply_cpu(const char *up, const char *down) {
    safe_write("/sys/devices/system/cpu/cpufreq/policy0/sugov_ext/up_rate_limit_us", up);
    safe_write("/sys/devices/system/cpu/cpufreq/policy0/sugov_ext/down_rate_limit_us", down);
    safe_write("/sys/devices/system/cpu/cpufreq/policy6/sugov_ext/up_rate_limit_us", up);
    safe_write("/sys/devices/system/cpu/cpufreq/policy6/sugov_ext/down_rate_limit_us", down);
}

static void apply_cpu_caps(const char *p0_max, const char *p6_max) {
    if (p0_max && *p0_max) {
        safe_write("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", p0_max);
    }
    if (p6_max && *p6_max) {
        safe_write("/sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq", p6_max);
    }
}

static void apply_cpusets(const char *bg, const char *sysbg) {
    if (bg && *bg) {
        safe_write("/dev/cpuset/background/cpus", bg);
    }
    if (sysbg && *sysbg) {
        safe_write("/dev/cpuset/system-background/cpus", sysbg);
    }
}

static void apply_charge_bypass(const char *val) {
    safe_write("/sys/class/power_supply/battery/disable", val);
}

static void apply_gpu(const char *khz) {
    safe_write("/sys/module/ged/parameters/gpu_cust_upbound_freq", khz);
}

static void apply_io(const char *kb) {
    DIR *d = opendir("/sys/block");
    if (!d) return;
    struct dirent *de;
    char path[256];
    while ((de = readdir(d)) != NULL) {
        if (strncmp(de->d_name, "sd", 2) == 0) {
            snprintf(path, sizeof(path), "/sys/block/%s/queue/read_ahead_kb", de->d_name);
            safe_write(path, kb);
        }
    }
    closedir(d);
}

static void apply_vm(const char *exp, const char *wb, const char *ratio, const char *swap) {
    safe_write("/proc/sys/vm/dirty_expire_centisecs", exp);
    safe_write("/proc/sys/vm/dirty_writeback_centisecs", wb);
    safe_write("/proc/sys/vm/dirty_ratio", ratio);
    safe_write("/proc/sys/vm/swappiness", swap);
}

static int snapshot_hw(const char *orig_file) {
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
    if (safe_read("/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq", buf, sizeof(buf)) == 0)
        fprintf(fp, "cpu_max_p0=%s\n", buf);
    if (safe_read("/sys/devices/system/cpu/cpufreq/policy6/scaling_max_freq", buf, sizeof(buf)) == 0)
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

static void print_usage(const char *prog) {
    fprintf(stderr, "Usage: %s <cmd> [args...]\n"
                    "Commands:\n"
                    "  w <path> <val>           Write value to sysfs/proc node\n"
                    "  r <path>                 Read and print value\n"
                    "  apply_cpu <up> <down>    Apply CPU sugov_ext rate limits\n"
                    "  apply_cpu_caps <p0> <p6> Apply CPU scaling_max_freq caps (kHz)\n"
                    "  apply_cpusets <bg> <sys> Apply cpusets for background & sys-bg\n"
                    "  charge_bypass <0|1>      Control battery charge bypass (disable charging)\n"
                    "  apply_gpu <khz>          Apply GPU cust upbound freq\n"
                    "  apply_io <kb>            Apply read_ahead_kb to /sys/block/sd*\n"
                    "  apply_vm <exp> <wb> <ratio> <swap> Apply VM tunables\n"
                    "  snapshot_hw <file>       Capture initial hardware state\n"
                    "  pin <pid> <cores>        Pin process to specific CPU cores (e.g. 6,7)\n"
                    "  poll_status              Fast probe of battery/temp, usb/online, soc_temp, drm dpms\n"
                    "  metrics                  Detailed single-line telemetry snapshot\n",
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
        char temp[32] = "0", chg[32] = "0", soc[32] = "0", disp[32] = "unknown";
        safe_read("/sys/class/power_supply/battery/temp", temp, sizeof(temp));
        safe_read("/sys/class/power_supply/usb/online", chg, sizeof(chg));
        safe_read("/sys/class/thermal/thermal_zone0/temp", soc, sizeof(soc));
        safe_read("/sys/class/drm/card0-DSI-1/dpms", disp, sizeof(disp));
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
        printf("TEMP=%s CHG=%s SOC=%s BATT=%s GPU=%s CPU0=%s CPU6=%s\n",
               temp, chg, soc, batt, gpu, cpu0, cpu6);
        return 0;
    }

    print_usage(argv[0]);
    return 1;
}
