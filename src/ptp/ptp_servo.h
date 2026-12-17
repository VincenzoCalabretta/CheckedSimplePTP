#ifndef SAFE_PTP_PTP_SERVO_H
#define SAFE_PTP_PTP_SERVO_H

#include <stdint.h>

/*
 * Tuned for the fixed 1 ms Sync interval.
 *
 * Continuous-time equivalent gains:
 *   Kp = 20 s^-1
 *   Ki = 100 s^-2  (per-sample integral coefficient 0.1 ppb/ns)
 *
 * integral_q16 holds the integral term in 1/65536 ppb units.
 */
#define PTP_SERVO_KP_NS_TO_PPB 20LL
#define PTP_SERVO_SCALE_BITS 16
#define PTP_SERVO_SCALE (1LL << PTP_SERVO_SCALE_BITS)
#define PTP_SERVO_KI_DIVISOR 10LL
#define PTP_SERVO_MAX_FREQ_PPB 200000LL
#define PTP_SERVO_STEP_THRESHOLD_NS 1000LL

struct ptp_servo {
    int initialized;
    int64_t integral_q16;
    int32_t frequency_ppb;
};

struct ptp_servo_action {
    int has_step;
    int64_t step_ns;
    int32_t frequency_ppb;
};

void ptp_servo_reset(struct ptp_servo *servo);
void ptp_servo_update(struct ptp_servo *servo, int64_t offset_from_master_ns,
                      struct ptp_servo_action *action);

#endif
