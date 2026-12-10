/*
 * PowerGuard — pure-logic engine unit tests (v3.0)
 *
 * Compiles the real daemon source (no mocks, no filesystem) with PG_NO_MAIN and exercises
 * the thermal hysteresis, cap-aware node assertion, baseline validation, charger presence,
 * and single-instance flocking. Zero charging or fuel-gauge logic.
 *
 * Build/run: clang -O1 -Wall -Wextra -Werror -DPG_NO_MAIN -I../src \
 *                tests/test_charge_machine.c -o /tmp/t && /tmp/t
 */
#define PG_NO_MAIN
#include "../src/pg_ctl.c"

static int failures = 0;
static int checks = 0;

#define CHECK(cond, msg) do { \
    checks++; \
    if (!(cond)) { failures++; printf("FAIL %s:%d %s\n", __FILE__, __LINE__, (msg)); } \
} while (0)

static const char *tmpdir(void) {
    const char *t = getenv("TMPDIR");
    return (t && *t) ? t : "/data/data/com.termux/files/usr/tmp";
}

static void test_charger_presence(void) {
    /* Measured on device: charging happens with usb/online=0 and primary_chg/online=5. */
    CHECK(presence_from(0, 5, 0, 0, 0, "Charging") == 1, "primary_chg alone detects the charger");
    CHECK(presence_from(0, 0, 0, 0, 0, "Charging") == 1, "status=Charging alone detects it");
    CHECK(presence_from(0, 0, 0, 0, 0, "Full") == 1, "status=Full counts as plugged");
    CHECK(presence_from(0, 0, 0, 0, 0, "Discharging") == 0, "discharging is not plugged");
    CHECK(presence_from(1, 0, 0, 0, 0, "Discharging") == 1, "usb online still works where present");
    CHECK(presence_from(0, 0, 1, 0, 0, "Discharging") == 1, "ac online honoured");
    CHECK(presence_from(0, 0, 0, 1, 0, "Discharging") == 1, "dc online honoured");
    CHECK(presence_from(0, 0, 0, 0, 1, "Discharging") == 1, "wireless online honoured");
}

static void test_thermal_hysteresis(void) {
    ThermalResult r;

    /* Units: battery = deci-C (350 = 35.0C), SoC = milli-C (40000 = 40.0C). */
    r = thermal_decide_3(429, 40000, 0, 0);
    CHECK(r.throttled == 0 && r.event == NULL, "42.9C does not trip");

    r = thermal_decide_3(430, 40000, 0, 0);
    CHECK(r.throttled == 1 && strcmp(r.event, "trip") == 0, "43.0C trips");
    CHECK(r.measured == 1, "trip is based on a real measurement");

    r = thermal_decide_3(350, 70000, 0, 0);
    CHECK(r.throttled == 1 && strcmp(r.event, "trip") == 0, "70.0C SoC trips");

    /* Hysteresis: must not clear immediately after a trip. */
    r = thermal_decide_3(396, 40000, 0, 1);
    CHECK(r.throttled == 1 && r.event == NULL, "39.6C keeps throttling");
    r = thermal_decide_3(395, 40000, 0, 1);
    CHECK(r.throttled == 0 && strcmp(r.event, "clear") == 0, "39.5C clears");

    r = thermal_decide_3(350, 56001, 0, 1);
    CHECK(r.throttled == 1, "56.1C SoC keeps throttling");
    r = thermal_decide_3(350, 56000, 0, 1);
    CHECK(r.throttled == 0, "56.0C SoC clears");

    /* Fail-safe: no readings means no opinion (never a fake clear, never a fake trip). */
    r = thermal_decide_3(0, 0, 0, 1);
    CHECK(r.measured == 0 && strcmp(r.event, "degraded") == 0, "unreadable sensors -> degraded");
    CHECK(r.throttled == 1, "degraded keeps the previous state");
    r = thermal_decide_3(0, 0, 0, 0);
    CHECK(r.throttled == 0, "degraded does not invent throttling");

    /* One zone alive is enough to trip. */
    r = thermal_decide_3(0, 72000, 0, 0);
    CHECK(r.throttled == 1 && r.measured == 1, "SoC alone can trip with battery unreadable");
    r = thermal_decide_3(440, 0, 0, 0);
    CHECK(r.throttled == 1, "battery alone can trip");

    /* 3-zone skin (shell_max) hysteresis: trip >= 45.0C, clear <= 41.5C. */
    r = thermal_decide_3(350, 40000, 44999, 0);
    CHECK(r.throttled == 0 && r.event == NULL, "44.9C skin does not trip");
    r = thermal_decide_3(350, 40000, 45000, 0);
    CHECK(r.throttled == 1 && strcmp(r.event, "trip") == 0, "45.0C skin trips");
    r = thermal_decide_3(350, 40000, 41501, 1);
    CHECK(r.throttled == 1 && r.event == NULL, "41.501C skin keeps throttling");
    r = thermal_decide_3(350, 40000, 41500, 1);
    CHECK(r.throttled == 0 && strcmp(r.event, "clear") == 0, "41.5C skin clears");
}

static void test_thermal_zone_resolution(void) {
    char root[256], z0[288], z9[288], p0[320], p9[320], out[288];
    snprintf(root, sizeof(root), "%s/pg_tz_test", tmpdir());
    snprintf(z0, sizeof(z0), "%s/thermal_zone0", root);
    snprintf(z9, sizeof(z9), "%s/thermal_zone9", root);
    mkdir(root, 0755);
    mkdir(z0, 0755);
    mkdir(z9, 0755);
    snprintf(p0, sizeof(p0), "%s/type", z0);
    snprintf(p9, sizeof(p9), "%s/type", z9);
    FILE *f0 = fopen(p0, "w"); if (f0) { fputs("battery\n", f0); fclose(f0); }
    FILE *f9 = fopen(p9, "w"); if (f9) { fputs("soc_max\n", f9); fclose(f9); }

    CHECK(resolve_thermal_zone_in(root, "soc_max", out, sizeof(out)) == 0, "resolves soc_max in zone9");
    CHECK(strstr(out, "thermal_zone9/temp") != NULL, "matched zone9 temp path");
    CHECK(resolve_thermal_zone_in(root, "nonexistent", out, sizeof(out)) == 1, "missing type returns 1");

    remove(p0); remove(p9); rmdir(z0); rmdir(z9); rmdir(root);
}

static void test_set_description_self_heal(void) {
    char mdir[256], mprop[288], lck[288], buf[1024];
    snprintf(mdir, sizeof(mdir), "%s/pg_modprop_test", tmpdir());
    snprintf(mprop, sizeof(mprop), "%s/module.prop", mdir);
    snprintf(lck, sizeof(lck), "%s/.module_prop.lock", mdir);
    mkdir(mdir, 0755);

    /* Simulate truncated module.prop with only description= */
    FILE *f = fopen(mprop, "w");
    if (f) { fputs("description=stale\n", f); fclose(f); }
    set_description(mdir, "auto: balanced | 80% 30.0C battery | thermal ok");

    FILE *r = fopen(mprop, "r");
    size_t n = r ? fread(buf, 1, sizeof(buf) - 1, r) : 0;
    if (r) fclose(r);
    buf[n] = '\0';
    CHECK(strstr(buf, "id=pacman-powerguard\n") != NULL, "self-heals missing id=");
    CHECK(strstr(buf, "name=PowerGuard (Pacman MT6886)\n") != NULL, "self-heals missing name=");
    CHECK(strstr(buf, "description=auto: balanced") != NULL, "writes updated description=");

    remove(mprop); remove(lck); rmdir(mdir);
}

static void test_instance_lock(void) {
    char p[256];
    snprintf(p, sizeof(p), "%s/pg_instance_test.lock", tmpdir());
    remove(p);

    int a = acquire_instance_lock(p);
    CHECK(a >= 0, "first instance acquires the lock");

    int b = acquire_instance_lock(p);
    CHECK(b < 0, "second instance is refused while the first holds it");

    if (a >= 0) close(a);
    int c = acquire_instance_lock(p);
    CHECK(c >= 0, "lock is re-acquirable after release");
    if (c >= 0) close(c);
    remove(p);
}

static void write_file_helper(const char *path, const char *content) {
    FILE *f = fopen(path, "w");
    if (!f) { failures++; printf("FAIL cannot write %s\n", path); return; }
    fputs(content, f);
    fclose(f);
}

/* Baseline validation: the poison set must catch PowerGuard's own sugov values but must NOT
 * reject the platform's own cpuset values (0-2/0-3 are used by system_server itself). */
static void test_baseline_validation(void) {
    char p[256], missing[64];
    snprintf(p, sizeof(p), "%s/pg_baseline_test.conf", tmpdir());

    write_file_helper(p, "cpu_up=1000\ncpu_down=1000\ncpuset_bg=0-2\ncpuset_sysbg=0-3\ncpu_max_p0=2000000\n");
    CHECK(snapshot_is_sane(p, missing, sizeof(missing)) == 1, "complete capture is sane");
    CHECK(snapshot_looks_poisoned(p) == 0, "platform cpuset 0-2 is NOT poisoning");

    write_file_helper(p, "gpu_up=1010000\ncpuset_bg=0-2\n");
    CHECK(snapshot_is_sane(p, missing, sizeof(missing)) == 0, "missing cpu_up is rejected");
    CHECK(strstr(missing, "cpu_up=") != NULL, "rejection names the missing key");

    write_file_helper(p, "cpu_up=1000\ncpu_down=4000\n");
    CHECK(snapshot_is_sane(p, missing, sizeof(missing)) == 1, "tuned capture is structurally sane");
    CHECK(snapshot_looks_poisoned(p) == 1, "cpu_down=4000 is detected as poisoning");

    write_file_helper(p, "cpu_up=25000\ncpu_down=500\n");
    CHECK(snapshot_looks_poisoned(p) == 1, "sleep rate limits are detected as poisoning");

    remove(p);
}

static void test_cap_aware_node_assertion(void) {
    const char *cap = "/sys/devices/system/cpu/cpufreq/policy0/scaling_max_freq";
    CHECK(node_ok(cap, "2000000", "2000000") == 1, "cap equal passes");
    CHECK(node_ok(cap, "2000000", "1200000") == 1, "kernel-clamped cap still enforced");
    CHECK(node_ok(cap, "1200000", "1500000") == 0, "cap exceeded fails");

    const char *vm = "/proc/sys/vm/dirty_ratio";
    CHECK(node_ok(vm, "20", "20") == 1, "exact match passes");
    CHECK(node_ok(vm, "20", "30") == 0, "mismatch fails");
    CHECK(node_ok(vm, "20", "") == 0, "empty live fails");
}

static void test_action_menu_dispatch(void) {
    CHECK(dispatch_menu_key('0', "balanced") == 0, "0 exits cleanly");
    CHECK(dispatch_menu_key('q', "balanced") == 0, "q exits cleanly");
    CHECK(dispatch_menu_key('Q', "balanced") == 0, "Q exits cleanly");
    CHECK(dispatch_menu_key('6', "balanced") == 0 || dispatch_menu_key('6', "balanced") > 0, "drift returns node diff count cleanly");
    CHECK(dispatch_menu_key('x', "balanced") == 1, "unknown key returns 1");
}

int main(void) {
    test_cap_aware_node_assertion();
    test_baseline_validation();
    test_thermal_hysteresis();
    test_thermal_zone_resolution();
    test_set_description_self_heal();
    test_action_menu_dispatch();
    test_charger_presence();
    test_instance_lock();

    printf("engine-tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
