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
    r = thermal_decide(429, 40000, 0);
    CHECK(r.throttled == 0 && r.event == NULL, "42.9C does not trip");

    r = thermal_decide(430, 40000, 0);
    CHECK(r.throttled == 1 && strcmp(r.event, "trip") == 0, "43.0C trips");
    CHECK(r.measured == 1, "trip is based on a real measurement");

    r = thermal_decide(350, 70000, 0);
    CHECK(r.throttled == 1 && strcmp(r.event, "trip") == 0, "70.0C SoC trips");

    /* Hysteresis: must not clear immediately after a trip. */
    r = thermal_decide(396, 40000, 1);
    CHECK(r.throttled == 1 && r.event == NULL, "39.6C keeps throttling");
    r = thermal_decide(395, 40000, 1);
    CHECK(r.throttled == 0 && strcmp(r.event, "clear") == 0, "39.5C clears");

    r = thermal_decide(350, 56001, 1);
    CHECK(r.throttled == 1, "56.1C SoC keeps throttling");
    r = thermal_decide(350, 56000, 1);
    CHECK(r.throttled == 0, "56.0C SoC clears");

    /* Fail-safe: no readings means no opinion (never a fake clear, never a fake trip). */
    r = thermal_decide(0, 0, 1);
    CHECK(r.measured == 0 && strcmp(r.event, "degraded") == 0, "unreadable sensors -> degraded");
    CHECK(r.throttled == 1, "degraded keeps the previous state");
    r = thermal_decide(0, 0, 0);
    CHECK(r.throttled == 0, "degraded does not invent throttling");

    /* One zone alive is enough to trip. */
    r = thermal_decide(0, 72000, 0);
    CHECK(r.throttled == 1 && r.measured == 1, "SoC alone can trip with battery unreadable");
    r = thermal_decide(440, 0, 0);
    CHECK(r.throttled == 1, "battery alone can trip");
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

int main(void) {
    test_cap_aware_node_assertion();
    test_baseline_validation();
    test_thermal_hysteresis();
    test_charger_presence();
    test_instance_lock();

    printf("engine-tests: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
