#include "src/ptp/ptp_math.h"

#include <stdio.h>

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,          \
                          __LINE__, #cond);                                       \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static void test_timestamp_conversion(void)
{
    struct ptp_timestamp ts = { .seconds = 1234, .nanos = 999999999u };
    struct ptp_timestamp back;
    int64_t ns = 0;

    CHECK(ptp_timestamp_to_ns(&ts, &ns) == 0);
    CHECK(ns == 1234LL * 1000000000LL + 999999999LL);
    CHECK(ptp_ns_to_timestamp(ns, &back) == 0);
    CHECK(back.seconds == 1234u && back.nanos == 999999999u);
    CHECK(ptp_ns_to_timestamp(0, &back) == 0);
    CHECK(back.seconds == 0u && back.nanos == 0u);
    CHECK(ptp_ns_to_timestamp(-1, &back) != 0);

    ts.seconds = PTP_MAX_TIMESTAMP_SECONDS;
    ts.nanos = 0;
    CHECK(ptp_timestamp_to_ns(&ts, &ns) == 0);
    CHECK(ptp_ns_to_timestamp(ns, &back) == 0);
    CHECK(back.seconds == PTP_MAX_TIMESTAMP_SECONDS);
    ts.seconds++;
    CHECK(ptp_timestamp_to_ns(&ts, &ns) != 0);
    ts.seconds = 0;
    ts.nanos = 1000000000u;
    CHECK(ptp_timestamp_to_ns(&ts, &ns) != 0);
    ts.nanos = 0;
    CHECK(ptp_ns_to_timestamp(INT64_MAX, &back) != 0);
}

static void test_correction(void)
{
    CHECK(ptp_correction_to_ns(0) == 0);
    CHECK(ptp_correction_to_ns(1) == 0);
    CHECK(ptp_correction_to_ns(65535) == 0);
    CHECK(ptp_correction_to_ns(65536) == 1);
    CHECK(ptp_correction_to_ns(65537) == 1);
    CHECK(ptp_correction_to_ns(131071) == 1);
    CHECK(ptp_correction_to_ns(131072) == 2);
    CHECK(ptp_correction_to_ns(-1) == -1);
    CHECK(ptp_correction_to_ns(-65535) == -1);
    CHECK(ptp_correction_to_ns(-65536) == -1);
    CHECK(ptp_correction_to_ns(-65537) == -2);
    CHECK(ptp_correction_to_ns(-131072) == -2);
    CHECK(ptp_correction_to_ns(-131073) == -3);
}

static void test_e2e(void)
{
    struct ptp_e2e_result r;
    const int64_t base = 1000000000000LL;

    /* master=base, slave runs +500 ns; symmetric delay 1000 ns */
    CHECK(ptp_e2e_compute(base, base + 1000 + 500, base + 100000 + 500,
                          base + 100000 + 1000, 0, 0, &r) == 0);
    CHECK(r.mean_path_delay_ns == 1000);
    CHECK(r.offset_from_master_ns == 500);

    /* slave runs -500 ns */
    CHECK(ptp_e2e_compute(base, base + 1000 - 500, base + 100000 - 500,
                          base + 100000 + 1000, 0, 0, &r) == 0);
    CHECK(r.mean_path_delay_ns == 1000);
    CHECK(r.offset_from_master_ns == -500);

    /* forward path 1200 ns, reverse path 800 ns: delay estimate 1000, bias +200 */
    CHECK(ptp_e2e_compute(base, base + 1200, base + 100000, base + 100000 + 800,
                          0, 0, &r) == 0);
    CHECK(r.mean_path_delay_ns == 1000);
    CHECK(r.offset_from_master_ns == 200);

    /* correction fields: +65536 fs = +1 ns on Sync, +3*65536 on Delay_Resp */
    CHECK(ptp_e2e_compute(base, base + 1000, base + 100000, base + 100000 + 1000,
                          65536, 3 * 65536, &r) == 0);
    CHECK(r.mean_path_delay_ns == 1001);
    CHECK(r.offset_from_master_ns == -2);

    /* negative correction shifts the other way: -2 ns on Sync */
    CHECK(ptp_e2e_compute(base, base + 1000, base + 100000, base + 100000 + 1000,
                          -2 * 65536, 0, &r) == 0);
    CHECK(r.mean_path_delay_ns == 1001);
    CHECK(r.offset_from_master_ns == 1);

    /* negative path delay is rejected */
    CHECK(ptp_e2e_compute(base + 10000, base, base + 100000, base + 100010, 0, 0, &r) != 0);
}

int main(void)
{
    test_timestamp_conversion();
    test_correction();
    test_e2e();

    if (failures != 0) {
        (void)fprintf(stderr, "%d math checks failed\n", failures);
        return 1;
    }
    (void)printf("math tests passed\n");
    return 0;
}
