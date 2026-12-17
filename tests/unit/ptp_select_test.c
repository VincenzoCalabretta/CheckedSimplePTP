#include "src/ptp/ptp_select.h"

#include <stdio.h>
#include <string.h>

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,          \
                          __LINE__, #cond);                                       \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static struct ptp_clock_id clock_id(unsigned last)
{
    struct ptp_clock_id id = { { 0x02, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00, 0x00 } };
    id.bytes[7] = (uint8_t)last;
    return id;
}

static struct ptp_candidate candidate(unsigned priority, unsigned last)
{
    struct ptp_candidate c;
    c.priority = (uint8_t)priority;
    c.grandmaster = clock_id(last);
    return c;
}

static struct ptp_foreign_record record(unsigned priority, unsigned last,
                                        uint16_t steps, unsigned sender_port)
{
    struct ptp_foreign_record r;
    memset(&r, 0, sizeof(r));
    r.valid = 1;
    r.candidate = candidate(priority, last);
    r.steps_removed = steps;
    r.sender.clock = clock_id(last);
    r.sender.port = (uint16_t)sender_port;
    r.expiry_ns = 1000;
    return r;
}

static void test_candidate_compare(void)
{
    struct ptp_candidate a = candidate(10, 2);
    struct ptp_candidate b = candidate(10, 2);
    struct ptp_candidate c = candidate(11, 1);
    struct ptp_candidate d = candidate(10, 3);
    struct ptp_candidate e = candidate(9, 9);

    CHECK(ptp_candidate_compare(&a, &b) == 0);
    CHECK(ptp_candidate_compare(&a, &c) == -1);
    CHECK(ptp_candidate_compare(&c, &a) == 1);
    CHECK(ptp_candidate_compare(&a, &d) == -1);
    CHECK(ptp_candidate_compare(&d, &a) == 1);
    CHECK(ptp_candidate_compare(&a, &e) == 1);
    CHECK(ptp_candidate_compare(&e, &a) == -1);
}

static void test_selection(void)
{
    struct ptp_candidate own = candidate(10, 1);
    struct ptp_foreign_record records[PTP_PORT_COUNT];
    struct ptp_selection sel;

    memset(records, 0, sizeof(records));
    ptp_selection_compute(&own, records, &sel);
    CHECK(sel.is_grandmaster == 1);
    CHECK(sel.slave_port == -1);
    CHECK(ptp_candidate_compare(&sel.selected, &own) == 0);
    CHECK(sel.selected_steps == 0);
    CHECK(ptp_selection_master_steps(&sel) == 0);

    records[0] = record(20, 5, 1, 1);
    records[1] = record(30, 5, 1, 1);
    ptp_selection_compute(&own, records, &sel);
    CHECK(sel.is_grandmaster == 1);

    records[0] = record(5, 5, 1, 1);
    records[1] = record(30, 5, 1, 1);
    ptp_selection_compute(&own, records, &sel);
    CHECK(sel.is_grandmaster == 0);
    CHECK(sel.slave_port == 0);
    CHECK(sel.selected.priority == 5);
    CHECK(sel.selected_steps == 1);
    CHECK(ptp_selection_master_steps(&sel) == 2);

    /* same priority: lower grandmaster identity wins */
    records[0] = record(5, 7, 1, 1);
    records[1] = record(5, 5, 3, 1);
    ptp_selection_compute(&own, records, &sel);
    CHECK(sel.slave_port == 1);
    CHECK(sel.selected.grandmaster.bytes[7] == 5);

    /* same grandmaster and steps: lower port wins */
    records[0] = record(5, 5, 3, 1);
    records[1] = record(5, 5, 3, 1);
    ptp_selection_compute(&own, records, &sel);
    CHECK(sel.slave_port == 0);

    /* same grandmaster: fewer steps wins in either port order */
    records[0] = record(5, 5, 4, 1);
    records[1] = record(5, 5, 2, 1);
    ptp_selection_compute(&own, records, &sel);
    CHECK(sel.slave_port == 1);
    CHECK(sel.selected_steps == 2);

    records[0] = record(5, 5, 2, 1);
    records[1] = record(5, 5, 4, 1);
    ptp_selection_compute(&own, records, &sel);
    CHECK(sel.slave_port == 0);
    CHECK(sel.selected_steps == 2);

    /* equal to own candidate and steps: own wins */
    records[0] = record(10, 1, 0, 1);
    records[1].valid = 0;
    ptp_selection_compute(&own, records, &sel);
    CHECK(sel.is_grandmaster == 1);
    CHECK(sel.slave_port == -1);
}

static void test_record_install(void)
{
    struct ptp_foreign_record rec;
    struct ptp_frame frame;
    uint64_t now = 5000;

    memset(&rec, 0, sizeof(rec));
    memset(&frame, 0, sizeof(frame));
    frame.message_type = PTP_MSG_ANNOUNCE;
    frame.source.clock = clock_id(9);
    frame.source.port = 1;
    frame.announce.priority1 = 42;
    frame.announce.grandmaster = clock_id(3);
    frame.announce.steps_removed = 7;
    CHECK(ptp_foreign_record_install(&rec, &frame, now) == 0);
    CHECK(rec.valid == 1);
    CHECK(rec.candidate.priority == 42);
    CHECK(rec.candidate.grandmaster.bytes[7] == 3);
    CHECK(rec.steps_removed == 7);
    CHECK(rec.sender.port == 1);
    CHECK(rec.expiry_ns == now + PTP_ANNOUNCE_TIMEOUT_NS);
    CHECK(rec.sender.clock.bytes[7] == 9);

    frame.message_type = PTP_MSG_SYNC;
    CHECK(ptp_foreign_record_install(&rec, &frame, now) != 0);
    frame.message_type = PTP_MSG_ANNOUNCE;
    frame.announce.steps_removed = 0xfffdu;
    CHECK(ptp_foreign_record_install(&rec, &frame, now) == 0);
    frame.announce.steps_removed = 0xfffeu;
    CHECK(ptp_foreign_record_install(&rec, &frame, now) != 0);
    frame.announce.steps_removed = 0xffffu;
    CHECK(ptp_foreign_record_install(&rec, &frame, now) != 0);
}

static void test_record_expire(void)
{
    struct ptp_foreign_record rec;

    memset(&rec, 0, sizeof(rec));
    CHECK(ptp_foreign_record_expire(&rec, 1000000000ULL) == 0);

    rec.valid = 1;
    rec.expiry_ns = 300000000ULL;
    CHECK(ptp_foreign_record_expire(&rec, 299999999ULL) == 0);
    CHECK(rec.valid == 1);
    CHECK(ptp_foreign_record_expire(&rec, 300000000ULL) == 1);
    CHECK(rec.valid == 0);
    CHECK(ptp_foreign_record_expire(&rec, 300000001ULL) == 0);
}

int main(void)
{
    test_candidate_compare();
    test_selection();
    test_record_install();
    test_record_expire();
    if (failures != 0) {
        (void)fprintf(stderr, "%d select checks failed\n", failures);
        return 1;
    }
    (void)printf("selection tests passed\n");
    return 0;
}
