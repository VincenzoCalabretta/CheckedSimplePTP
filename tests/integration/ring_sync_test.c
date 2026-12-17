#include "src/manager/manager.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static int fail_mgr(struct mgr *mgr, const char *what, const char *err)
{
    (void)fprintf(stderr, "%s: %s\n", what, err);
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        (void)fprintf(stderr, "node %u log: %s\n", i, mgr_guest_log(mgr, i));
    }
    return 1;
}

static int64_t node_offset(struct mgr *mgr, unsigned node, unsigned reference, char *err,
                           size_t err_size)
{
    uint64_t a = 0;
    uint64_t b = 0;
    if (mgr_node_time(mgr, node, &a) != 0 || mgr_node_time(mgr, reference, &b) != 0) {
        (void)fprintf(stderr, "%s\n", err);
        return INT64_MAX;
    }
    (void)err_size;
    return (int64_t)a - (int64_t)b;
}

int main(void)
{
    const char *elf = getenv("GUEST_ELF");
    struct mgr *mgr = NULL;
    char err[512];
    char zero_err[1] = { 0 };
    int rc = 1;

    if (elf == NULL) {
        (void)fprintf(stderr, "GUEST_ELF not set\n");
        return 1;
    }
    if (mgr_create(elf, &mgr, err, sizeof(err)) != 0) {
        (void)fprintf(stderr, "mgr_create: %s\n", err);
        return 1;
    }
    if (mgr_run_until(mgr, 10000000000ULL, err, sizeof(err)) != 0) {
        rc = fail_mgr(mgr, "run_until 10s", err);
        goto out;
    }
    uint64_t a = 0;
    uint64_t b = 0;
    uint64_t c = 0;
    (void)mgr_node_time(mgr, 0, &a);
    (void)mgr_node_time(mgr, 1, &b);
    (void)mgr_node_time(mgr, 2, &c);
    int64_t off_b = node_offset(mgr, 1, 0, zero_err, 0);
    int64_t off_c = node_offset(mgr, 2, 0, zero_err, 0);
    (void)printf("KVM ring: now=%llu B-A=%lld C-A=%lld frames AB=%llu BC=%llu CA=%llu\n",
                 (unsigned long long)mgr_now(mgr), (long long)off_b, (long long)off_c,
                 (unsigned long long)mgr_link_frames(mgr, 0),
                 (unsigned long long)mgr_link_frames(mgr, 1),
                 (unsigned long long)mgr_link_frames(mgr, 2));
    if (off_b <= -100 || off_b >= 100) {
        (void)fprintf(stderr, "B not within 100 ns of A\n");
        goto out;
    }
    if (off_c <= -300 || off_c >= 300) {
        (void)fprintf(stderr, "C not within 300 ns of A\n");
        goto out;
    }
    if (mgr_link_frames(mgr, 0) == 0 || mgr_link_frames(mgr, 1) == 0) {
        (void)fprintf(stderr, "active links did not carry PTP traffic\n");
        goto out;
    }
    if (mgr_link_frames(mgr, 2) != 0) {
        (void)fprintf(stderr, "passive ring link carried traffic\n");
        goto out;
    }
    if (mgr_stop(mgr, err, sizeof(err)) != 0) {
        rc = fail_mgr(mgr, "stop", err);
        goto out;
    }
    rc = 0;
out:
    mgr_destroy(mgr);
    return rc;
}
