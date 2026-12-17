#include "ptp_select.h"

#define PTP_STEPS_MAX_ACCEPTED 0xfffdu

static int compare_bytes(const uint8_t *a, const uint8_t *b, size_t count)
{
    for (size_t i = 0; i < count; i++) {
        if (a[i] < b[i]) {
            return -1;
        }
        if (a[i] > b[i]) {
            return 1;
        }
    }
    return 0;
}

int ptp_candidate_compare(const struct ptp_candidate *a, const struct ptp_candidate *b)
{
    if (a->priority < b->priority) {
        return -1;
    }
    if (a->priority > b->priority) {
        return 1;
    }
    return compare_bytes(a->grandmaster.bytes, b->grandmaster.bytes,
                         sizeof(a->grandmaster.bytes));
}

static int foreign_better(const struct ptp_foreign_record *record, int port,
                          const struct ptp_candidate *best_candidate,
                          uint16_t best_steps, int best_port, int best_is_own)
{
    int cmp = ptp_candidate_compare(&record->candidate, best_candidate);

    if (cmp < 0) {
        return 1;
    }
    if (cmp > 0) {
        return 0;
    }
    if (record->steps_removed < best_steps) {
        return 1;
    }
    if (record->steps_removed > best_steps) {
        return 0;
    }
    if (best_is_own != 0) {
        return 0;
    }
    return port < best_port;
}

void ptp_selection_compute(const struct ptp_candidate *own,
                           const struct ptp_foreign_record records[PTP_PORT_COUNT],
                           struct ptp_selection *out)
{
    struct ptp_candidate best_candidate = *own;
    uint16_t best_steps = 0;
    int best_port = -1;
    int best_is_own = 1;

    for (int port = 0; port < PTP_PORT_COUNT; port++) {
        if (records[port].valid == 0) {
            continue;
        }
        if (foreign_better(&records[port], port, &best_candidate, best_steps,
                           best_port, best_is_own)) {
            best_candidate = records[port].candidate;
            best_steps = records[port].steps_removed;
            best_port = port;
            best_is_own = 0;
        }
    }

    out->selected = best_candidate;
    out->selected_steps = best_steps;
    out->is_grandmaster = best_is_own;
    out->slave_port = best_is_own != 0 ? -1 : best_port;
}

uint16_t ptp_selection_master_steps(const struct ptp_selection *selection)
{
    if (selection->is_grandmaster != 0) {
        return 0u;
    }
    return (uint16_t)(selection->selected_steps + 1u);
}

int ptp_foreign_record_install(struct ptp_foreign_record *record,
                              const struct ptp_frame *announce, uint64_t now)
{
    if (announce->message_type != PTP_MSG_ANNOUNCE) {
        return -1;
    }
    if (announce->announce.steps_removed > PTP_STEPS_MAX_ACCEPTED) {
        return -1;
    }
    record->valid = 1;
    record->candidate.priority = announce->announce.priority1;
    record->candidate.grandmaster = announce->announce.grandmaster;
    record->steps_removed = announce->announce.steps_removed;
    record->sender = announce->source;
    record->expiry_ns = now + PTP_ANNOUNCE_TIMEOUT_NS;
    return 0;
}

int ptp_foreign_record_expire(struct ptp_foreign_record *record, uint64_t now)
{
    if (record->valid == 0) {
        return 0;
    }
    if (now < record->expiry_ns) {
        return 0;
    }
    record->valid = 0;
    return 1;
}
