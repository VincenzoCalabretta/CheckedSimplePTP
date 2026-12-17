#include "ptp_servo.h"

static int64_t clamp_i64(int64_t value, int64_t limit)
{
    if (value > limit) {
        return limit;
    }
    if (value < -limit) {
        return -limit;
    }
    return value;
}

static int64_t abs_i64(int64_t value)
{
    if (value < 0) {
        return -value;
    }
    return value;
}

void ptp_servo_reset(struct ptp_servo *servo)
{
    servo->initialized = 0;
    servo->integral_q16 = 0;
    servo->frequency_ppb = 0;
}

void ptp_servo_update(struct ptp_servo *servo, int64_t offset_from_master_ns,
                      struct ptp_servo_action *action)
{
    action->has_step = 0;
    action->step_ns = 0;
    action->frequency_ppb = 0;

    if (!servo->initialized) {
        servo->initialized = 1;
        servo->integral_q16 = 0;
        if (abs_i64(offset_from_master_ns) > PTP_SERVO_STEP_THRESHOLD_NS) {
            action->has_step = 1;
            action->step_ns = -offset_from_master_ns;
            servo->frequency_ppb = 0;
            return;
        }
    }

    int64_t bounded = clamp_i64(offset_from_master_ns, PTP_SERVO_MAX_FREQ_PPB);
    int64_t integral_step_q16 = (bounded * PTP_SERVO_SCALE) / PTP_SERVO_KI_DIVISOR;
    int64_t integral = servo->integral_q16 - integral_step_q16;
    int64_t integral_limit = PTP_SERVO_MAX_FREQ_PPB * PTP_SERVO_SCALE;
    integral = clamp_i64(integral, integral_limit);
    int64_t frequency = integral / PTP_SERVO_SCALE - bounded * PTP_SERVO_KP_NS_TO_PPB;
    frequency = clamp_i64(frequency, PTP_SERVO_MAX_FREQ_PPB);

    servo->integral_q16 = integral;
    servo->frequency_ppb = (int32_t)frequency;
    action->frequency_ppb = (int32_t)frequency;
}
