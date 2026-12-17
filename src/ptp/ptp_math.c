#include "ptp_math.h"

int ptp_timestamp_to_ns(const struct ptp_timestamp *ts, int64_t *out_ns)
{
    if (ts->seconds > PTP_MAX_TIMESTAMP_SECONDS) {
        return -1;
    }
    if (ts->nanos >= 1000000000u) {
        return -1;
    }
    *out_ns = (int64_t)ts->seconds * PTP_NS_PER_SECOND + (int64_t)ts->nanos;
    return 0;
}

int ptp_ns_to_timestamp(int64_t ns, struct ptp_timestamp *out)
{
    if (ns < 0) {
        return -1;
    }
    uint64_t value = (uint64_t)ns;

    out->seconds = value / (uint64_t)PTP_NS_PER_SECOND;
    out->nanos = (uint32_t)(value % (uint64_t)PTP_NS_PER_SECOND);
    if (out->seconds > PTP_MAX_TIMESTAMP_SECONDS) {
        return -1;
    }
    return 0;
}

int64_t ptp_correction_to_ns(int64_t correction_fs)
{
    if (correction_fs >= 0) {
        return correction_fs / 65536;
    }
    return -(((-correction_fs) + 65535) / 65536);
}

int ptp_e2e_compute(int64_t sync_origin_ns, int64_t sync_rx_ns, int64_t delay_req_tx_ns,
                    int64_t delay_req_rx_ns, int64_t sync_correction_fs,
                    int64_t resp_correction_fs, struct ptp_e2e_result *out)
{
    int64_t t1 = sync_origin_ns + ptp_correction_to_ns(sync_correction_fs);
    int64_t t4 = delay_req_rx_ns + ptp_correction_to_ns(resp_correction_fs);
    int64_t master_to_slave = sync_rx_ns - t1;
    int64_t slave_to_master = t4 - delay_req_tx_ns;
    int64_t delay = (master_to_slave + slave_to_master) / 2;

    if (delay < 0) {
        return -1;
    }
    out->mean_path_delay_ns = delay;
    out->offset_from_master_ns = (master_to_slave - slave_to_master) / 2;
    return 0;
}
