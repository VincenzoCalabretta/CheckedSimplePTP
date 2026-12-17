#ifndef SAFE_PTP_PTP_MATH_H
#define SAFE_PTP_PTP_MATH_H

#include "ptp_wire.h"

#include <stdint.h>

#define PTP_NS_PER_SECOND 1000000000LL
/* Keeps all signed intermediate values comfortably inside int64_t. */
#define PTP_MAX_TIMESTAMP_SECONDS 4000000000ULL

struct ptp_e2e_result {
    int64_t mean_path_delay_ns;
    int64_t offset_from_master_ns;
};

int ptp_timestamp_to_ns(const struct ptp_timestamp *ts, int64_t *out_ns);
int ptp_ns_to_timestamp(int64_t ns, struct ptp_timestamp *out);
int64_t ptp_correction_to_ns(int64_t correction_fs);
int ptp_e2e_compute(int64_t sync_origin_ns, int64_t sync_rx_ns, int64_t delay_req_tx_ns,
                    int64_t delay_req_rx_ns, int64_t sync_correction_fs,
                    int64_t resp_correction_fs, struct ptp_e2e_result *out);

#endif
