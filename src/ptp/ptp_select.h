#ifndef SAFE_PTP_PTP_SELECT_H
#define SAFE_PTP_PTP_SELECT_H

#include "ptp_wire.h"

#include <stdint.h>

#define PTP_PORT_COUNT 2
#define PTP_ANNOUNCE_INTERVAL_NS 100000000ULL
#define PTP_ANNOUNCE_TIMEOUT_NS 300000000ULL

struct ptp_candidate {
    uint8_t priority;
    struct ptp_clock_id grandmaster;
};

struct ptp_foreign_record {
    int valid;
    struct ptp_candidate candidate;
    uint16_t steps_removed;
    struct ptp_port_id sender;
    uint64_t expiry_ns;
};

struct ptp_selection {
    int is_grandmaster;
    int slave_port; /* -1 for grandmaster */
    struct ptp_candidate selected;
    uint16_t selected_steps;
};

/* Returns -1 if a is better, 0 if equal, 1 if b is better. */
int ptp_candidate_compare(const struct ptp_candidate *a, const struct ptp_candidate *b);
void ptp_selection_compute(const struct ptp_candidate *own,
                           const struct ptp_foreign_record records[PTP_PORT_COUNT],
                           struct ptp_selection *out);
uint16_t ptp_selection_master_steps(const struct ptp_selection *selection);
int ptp_foreign_record_install(struct ptp_foreign_record *record,
                              const struct ptp_frame *announce, uint64_t now);
int ptp_foreign_record_expire(struct ptp_foreign_record *record, uint64_t now);

#endif
