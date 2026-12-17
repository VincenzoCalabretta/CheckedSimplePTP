#include "src/ptp/ptp_servo.h"

#include <stdio.h>
#include <stdlib.h>

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,          \
                          __LINE__, #cond);                                       \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static void test_first_sample(void)
{
    struct ptp_servo servo;
    struct ptp_servo_action action;

    ptp_servo_reset(&servo);
    ptp_servo_update(&servo, 5000, &action);
    CHECK(action.has_step == 1);
    CHECK(action.step_ns == -5000);
    CHECK(action.frequency_ppb == 0);
    CHECK(servo.frequency_ppb == 0);

    ptp_servo_reset(&servo);
    ptp_servo_update(&servo, -5000, &action);
    CHECK(action.has_step == 1);
    CHECK(action.step_ns == 5000);

    /* |offset| == threshold takes the PI path, not the step path. */
    ptp_servo_reset(&servo);
    ptp_servo_update(&servo, 1000, &action);
    CHECK(action.has_step == 0);
    CHECK(action.step_ns == 0);
    CHECK(action.frequency_ppb == -20100);
    CHECK(servo.integral_q16 == -100LL * PTP_SERVO_SCALE);

    ptp_servo_reset(&servo);
    ptp_servo_update(&servo, -1000, &action);
    CHECK(action.has_step == 0);
    CHECK(action.frequency_ppb == 20100);
    CHECK(servo.integral_q16 == 100LL * PTP_SERVO_SCALE);

    ptp_servo_reset(&servo);
    ptp_servo_update(&servo, 0, &action);
    CHECK(action.has_step == 0);
    CHECK(action.frequency_ppb == 0);
    CHECK(servo.integral_q16 == 0);
}

static void test_clamps(void)
{
    struct ptp_servo servo;
    struct ptp_servo_action action;
    const int64_t integral_limit = PTP_SERVO_MAX_FREQ_PPB * PTP_SERVO_SCALE;

    ptp_servo_reset(&servo);
    ptp_servo_update(&servo, 500, &action);
    CHECK(action.frequency_ppb == -10050);
    ptp_servo_update(&servo, 500, &action);
    CHECK(action.frequency_ppb == -10100);
    CHECK(servo.integral_q16 == -100LL * PTP_SERVO_SCALE);

    /* Huge positive offset clamps the proportional term and integral. */
    ptp_servo_reset(&servo);
    ptp_servo_update(&servo, 1000, &action);
    for (int i = 0; i < 15; i++) {
        ptp_servo_update(&servo, 1000000000, &action);
    }
    CHECK(action.frequency_ppb == -200000);
    CHECK(servo.integral_q16 == -integral_limit);

    /* Positive offset accumulation reaches and stays at the positive limit. */
    ptp_servo_reset(&servo);
    ptp_servo_update(&servo, -1000, &action);
    for (int i = 0; i < 2500; i++) {
        ptp_servo_update(&servo, -1000, &action);
    }
    CHECK(servo.integral_q16 == integral_limit);
    CHECK(servo.frequency_ppb == 200000);
    ptp_servo_update(&servo, -600, &action);
    CHECK(servo.integral_q16 == integral_limit);
    CHECK(action.frequency_ppb == 200000);
    ptp_servo_update(&servo, 500, &action);
    CHECK(servo.integral_q16 == (199950LL * PTP_SERVO_SCALE));
    CHECK(action.frequency_ppb == 189950);
}

static void test_closed_loop(void)
{
    struct ptp_servo servo;
    struct ptp_servo_action action;
    const int64_t drift_ppb = 100000; /* 100 ppm */
    const int64_t drift_scaled_per_tick = drift_ppb; /* 0.001 ns units per 1 ms */
    int64_t offset_scaled = 1000000000LL; /* 1 ms in 0.001 ns units */
    int64_t freq = 0;
    int64_t last_abs = 0;

    ptp_servo_reset(&servo);
    for (int sample = 0; sample < 3000; sample++) {
        int64_t offset_ns = offset_scaled / 1000LL;
        ptp_servo_update(&servo, offset_ns, &action);
        if (action.has_step != 0) {
            offset_scaled += action.step_ns * 1000LL;
        }
        freq = action.frequency_ppb;
        offset_scaled += drift_scaled_per_tick + freq;
        last_abs = offset_scaled >= 0 ? offset_scaled : -offset_scaled;
        if (sample >= 2000) {
            CHECK(last_abs <= 1000); /* within 1 ns */
        }
    }
    CHECK(freq < 0 && freq > -100100);
    (void)printf("servo closed loop: offset=%.3f ns freq=%lld ppb\n",
                 (double)last_abs / 1000.0, (long long)freq);
}

int main(void)
{
    test_first_sample();
    test_clamps();
    test_closed_loop();

    if (failures != 0) {
        (void)fprintf(stderr, "%d servo checks failed\n", failures);
        return 1;
    }
    (void)printf("servo tests passed\n");
    return 0;
}
