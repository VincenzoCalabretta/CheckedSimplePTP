#include "src/manager/manager.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;
static const char *g_elf;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,          \
                          __LINE__, #cond);                                       \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static int64_t offset(struct mgr *mgr, unsigned a, unsigned b)
{
    uint64_t ta = 0;
    uint64_t tb = 0;
    if (mgr_node_time(mgr, a, &ta) != 0 || mgr_node_time(mgr, b, &tb) != 0) {
        return INT64_MAX;
    }
    return (int64_t)ta - (int64_t)tb;
}

static int start_mgr(struct mgr **mgr, const char *name)
{
    char err[512];
    if (mgr_create(g_elf, mgr, err, sizeof(err)) != 0) {
        (void)fprintf(stderr, "%s: mgr_create: %s\n", name, err);
        return -1;
    }
    return 0;
}

static int run_until(struct mgr *mgr, const char *name, uint64_t time_ns)
{
    char err[512];
    if (mgr_run_until(mgr, time_ns, err, sizeof(err)) != 0) {
        (void)fprintf(stderr, "%s: run_until %llu: %s\n", name,
                      (unsigned long long)time_ns, err);
        for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
            (void)fprintf(stderr, "node %u log: %s\n", i, mgr_guest_log(mgr, i));
        }
        return -1;
    }
    return 0;
}

static void dump_coverage(struct mgr *mgr, const char *name)
{
    const char *dir = getenv("PTP_COV_DIR");
    if (dir == NULL || dir[0] == '\0') {
        return;
    }
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        size_t len = 0;
        const uint8_t *data = mgr_guest_coverage(mgr, i, &len);
        if (data == NULL || len == 0u) {
            (void)fprintf(stderr, "%s: node %u emitted no coverage\n", name, i);
            failures++;
            continue;
        }
        char path[1024];
        (void)snprintf(path, sizeof(path), "%s/%s-%ld-node%u.profraw", dir, name,
                       (long)getpid(), i);
        FILE *f = fopen(path, "wb");
        if (f == NULL || fwrite(data, 1, len, f) != len || fclose(f) != 0) {
            (void)fprintf(stderr, "%s: cannot write %s\n", name, path);
            failures++;
        }
    }
}

static int stop_and_dump(struct mgr *mgr, const char *name)
{
    char err[512];
    if (mgr_stop(mgr, err, sizeof(err)) != 0) {
        (void)fprintf(stderr, "%s: mgr_stop: %s\n", name, err);
        return -1;
    }
    dump_coverage(mgr, name);
    return 0;
}

static void test_grandmaster_failure(const char *name)
{
    struct mgr *mgr = NULL;
    if (start_mgr(&mgr, name) != 0) {
        return;
    }
    CHECK(run_until(mgr, name, 5000000000ULL) == 0);
    CHECK(mgr_fail_node(mgr, 0) == 0);
    CHECK(run_until(mgr, name, 6000000000ULL) == 0);
    int64_t c_b = offset(mgr, 2, 1);
    (void)printf("%s: A down, C-B=%lld ns\n", name, (long long)c_b);
    CHECK(c_b > -200 && c_b < 200);
    char err[512];
    CHECK(mgr_recover_node(mgr, 0, err, sizeof(err)) == 0);
    CHECK(run_until(mgr, name, 12000000000ULL) == 0);
    int64_t b_a = offset(mgr, 1, 0);
    int64_t c_a = offset(mgr, 2, 0);
    (void)printf("%s: A back, B-A=%lld ns C-A=%lld ns\n", name, (long long)b_a,
                 (long long)c_a);
    CHECK(b_a > -100 && b_a < 100);
    CHECK(c_a > -300 && c_a < 300);
    CHECK(mgr_link_frames(mgr, 2) == 0);
    (void)stop_and_dump(mgr, name);
    mgr_destroy(mgr);
}

static void test_intermediate_failure(const char *name)
{
    struct mgr *mgr = NULL;
    if (start_mgr(&mgr, name) != 0) {
        return;
    }
    CHECK(run_until(mgr, name, 5000000000ULL) == 0);
    CHECK(mgr_fail_node(mgr, 1) == 0);
    CHECK(run_until(mgr, name, 6000000000ULL) == 0);
    char err[512];
    CHECK(mgr_recover_node(mgr, 1, err, sizeof(err)) == 0);
    CHECK(run_until(mgr, name, 12000000000ULL) == 0);
    int64_t b_a = offset(mgr, 1, 0);
    int64_t c_a = offset(mgr, 2, 0);
    (void)printf("%s: B rebooted, B-A=%lld ns C-A=%lld ns\n", name, (long long)b_a,
                 (long long)c_a);
    CHECK(b_a > -100 && b_a < 100);
    CHECK(c_a > -300 && c_a < 300);
    CHECK(mgr_link_frames(mgr, 2) == 0);
    (void)stop_and_dump(mgr, name);
    mgr_destroy(mgr);
}

static void test_active_link_failure(const char *name)
{
    struct mgr *mgr = NULL;
    if (start_mgr(&mgr, name) != 0) {
        return;
    }
    CHECK(run_until(mgr, name, 5000000000ULL) == 0);
    uint64_t link1_before = mgr_link_frames(mgr, 1);
    mgr_set_link_down(mgr, 1, 1);
    CHECK(run_until(mgr, name, 6000000000ULL) == 0);
    CHECK(mgr_link_frames(mgr, 1) == link1_before);
    mgr_set_link_down(mgr, 1, 0);
    CHECK(run_until(mgr, name, 12000000000ULL) == 0);
    int64_t b_a = offset(mgr, 1, 0);
    int64_t c_a = offset(mgr, 2, 0);
    (void)printf("%s: link restored, B-A=%lld ns C-A=%lld ns\n", name, (long long)b_a,
                 (long long)c_a);
    CHECK(b_a > -100 && b_a < 100);
    CHECK(c_a > -300 && c_a < 300);
    CHECK(mgr_link_frames(mgr, 1) > link1_before);
    CHECK(mgr_link_frames(mgr, 2) == 0);
    (void)stop_and_dump(mgr, name);
    mgr_destroy(mgr);
}

int main(void)
{
    g_elf = getenv("GUEST_ELF");
    if (g_elf == NULL) {
        (void)fprintf(stderr, "GUEST_ELF not set\n");
        return 1;
    }
    test_grandmaster_failure("gm_fail");
    test_intermediate_failure("bc_fail");
    test_active_link_failure("link_fail");
    if (failures != 0) {
        (void)fprintf(stderr, "%d failover checks failed\n", failures);
        return 1;
    }
    (void)printf("KVM failover tests passed\n");
    return 0;
}
