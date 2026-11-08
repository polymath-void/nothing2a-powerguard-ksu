/*
 * PowerGuard — pure-logic unit tests (v2.3)
 *
 * Compiles the real daemon source (no mocks, no filesystem) with PG_NO_MAIN and exercises
 * the charge state machine and the cap-aware node assertion. This is the deterministic
 * gate for the riskiest logic in the module: the code that can strand charging.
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

#define CHECK_STATE(got, want, msg) do { \
    checks++; \
    ChargeState g_ = (got), w_ = (want); \
    if (g_ != w_) { failures++; \
        printf("FAIL %s:%d %s (got %s want %s)\n", __FILE__, __LINE__, (msg), \
               charge_state_name(g_), charge_state_name(w_)); } \
} while (0)

static ChargeInput in(int cap, int chg, int limit, int resume) {
    ChargeInput c;
    c.cc_on = 1; c.limit = limit; c.resume = resume;
    c.cap = cap; c.chg = chg;
    c.thermal = 0; c.full_override = 0; c.status_full = 0;
    c.prev = ST_IDLE;
    return c;
}

static void test_limit_cycle(void) {
    ChargeInput c = in(79, 1, 80, 75);
    CHECK_STATE(charge_decide(&c), ST_IDLE, "79% charging is not held");

    c = in(80, 1, 80, 75);
    CHECK_STATE(charge_decide(&c), ST_HOLD, "80% charging holds");

    c = in(95, 1, 80, 75);
    CHECK_STATE(charge_decide(&c), ST_HOLD, "95% charging holds");

    /* Latched hold: while plugged and above resume, stay held. */
    c = in(78, 1, 80, 75);
    c.prev = ST_HOLD;
    CHECK_STATE(charge_decide(&c), ST_HOLD, "latched hold above resume");

    c = in(75, 1, 80, 75);
    c.prev = ST_HOLD;
    CHECK_STATE(charge_decide(&c), ST_IDLE, "resume at threshold releases hold");

    c = in(60, 1, 80, 75);
    c.prev = ST_HOLD;
    CHECK_STATE(charge_decide(&c), ST_IDLE, "below resume releases hold");
}

static void test_unplugged_never_bypasses(void) {
    /* The invariant guard: battery/disable must never be 1 while unplugged. */
    for (int cap = 0; cap <= 100; cap++) {
        for (int prev = 0; prev < 4; prev++) {
            ChargeInput c = in(cap, 0, 80, 75);
            c.prev = (ChargeState)prev;
            ChargeState s = charge_decide(&c);
            CHECK(s != ST_HOLD && s != ST_THERMAL_BYPASS,
                  "unplugged must never hold/bypass");
        }
    }
}

static void test_limit_disabled_and_override(void) {
    ChargeInput c = in(95, 1, 80, 75);
    c.cc_on = 0;
    CHECK_STATE(charge_decide(&c), ST_IDLE, "limit disabled -> charge");

    c = in(95, 1, 80, 75);
    c.full_override = 1;
    CHECK_STATE(charge_decide(&c), ST_FULL_OVERRIDE, "override outranks hold");

    c = in(95, 1, 80, 75);
    c.thermal = 1;
    CHECK_STATE(charge_decide(&c), ST_THERMAL_BYPASS, "thermal outranks override");
}

static void test_thermal(void) {
    ChargeInput c = in(50, 1, 80, 75);
    c.thermal = 1;
    CHECK_STATE(charge_decide(&c), ST_THERMAL_BYPASS, "hot + plugged -> bypass");

    c = in(50, 0, 80, 75);
    c.thermal = 1;
    CHECK_STATE(charge_decide(&c), ST_IDLE, "hot + unplugged -> no bypass");
}

static void test_override_expiry(void) {
    CHECK(override_expiry_reason(99, 0, 10, 1, 75, 0) != NULL, "cap 99 ends override");
    CHECK(override_expiry_reason(100, 0, 10, 1, 75, 0) != NULL, "cap 100 ends override");
    CHECK(override_expiry_reason(97, 1, 10, 1, 75, 0) != NULL, "status=Full ends override");
    CHECK(override_expiry_reason(97, 0, 7 * 3600, 1, 75, 0) != NULL, "6h expiry");
    CHECK(override_expiry_reason(97, 0, 3600, 1, 75, 0) == NULL, "1h old override kept");
    /* Abandonment: unplugged for 3+ ticks ends it regardless of capacity. */
    CHECK(override_expiry_reason(97, 0, 10, 0, 75, 3) != NULL, "unplugged 3 ticks ends override");
    CHECK(override_expiry_reason(97, 0, 10, 0, 75, 2) == NULL, "2 ticks unplugged is not enough");
    /* Discharged down to the resume threshold. */
    CHECK(override_expiry_reason(70, 0, 10, 0, 75, 0) != NULL, "discharged to resume ends");
    CHECK(override_expiry_reason(97, 0, 10, 0, 75, 0) == NULL, "unplugged above resume, short blip kept");
    CHECK(override_expiry_reason(97, 0, -1, 1, 75, 0) == NULL, "unknown mtime is not an expiry");
    /* Charger re-negotiation blip while plugged must not end the override. */
    CHECK(override_expiry_reason(97, 0, 10, 1, 75, 5) == NULL, "plugged overrides unplug counter");
}

static const char *tmpdir(void) {
    const char *t = getenv("TMPDIR");
    return (t && *t) ? t : "/data/data/com.termux/files/usr/tmp";
}

static void write_file(const char *path, const char *content) {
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

    write_file(p, "cpu_up=1000\ncpu_down=1000\ncpuset_bg=0-2\ncpuset_sysbg=0-3\ncpu_max_p0=2000000\n");
    CHECK(snapshot_is_sane(p, missing, sizeof(missing)) == 1, "complete capture is sane");
    CHECK(snapshot_looks_poisoned(p) == 0, "platform cpuset 0-2 is NOT poisoning");

    write_file(p, "gpu_up=1010000\ncpuset_bg=0-2\n");
    CHECK(snapshot_is_sane(p, missing, sizeof(missing)) == 0, "missing cpu_up is rejected");
    CHECK(strstr(missing, "cpu_up=") != NULL, "rejection names the missing key");

    write_file(p, "cpu_up=1000\ncpu_down=4000\n");
    CHECK(snapshot_is_sane(p, missing, sizeof(missing)) == 1, "tuned capture is structurally sane");
    CHECK(snapshot_looks_poisoned(p) == 1, "cpu_down=4000 is detected as poisoning");

    write_file(p, "cpu_up=25000\ncpu_down=500\n");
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
    test_limit_cycle();
    test_unplugged_never_bypasses();
    test_limit_disabled_and_override();
    test_thermal();
    test_override_expiry();
    test_cap_aware_node_assertion();
    test_baseline_validation();

    printf("charge-machine: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}