#ifndef SAFE_PTP_MANAGER_INTERNAL_H
#define SAFE_PTP_MANAGER_INTERNAL_H

#include "manager.h"

#include <elf.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

struct kvm_run;

#define MGR_RAM_SIZE (16u * 1024u * 1024u)
#define MGR_MAX_FRAME 128u
#define MGR_RX_DEPTH 32u
#define MGR_DONE_DEPTH 64u
#define MGR_COV_CAPACITY (64u * 1024u)
#define MGR_EVENT_CAPACITY 65536u
#define MGR_SERIALIZATION_NS 1000ULL
#define MGR_PROPAGATION_NS 4000ULL

#define PAGE_TABLE_GPA 0x10000ULL
#define BOOT_INFO_GPA 0x18000ULL

enum event_type {
    EV_TX_START = 1,
    EV_RX = 2,
    EV_WAIT_TIMER = 3
};

struct mgr_event {
    uint64_t time;
    uint64_t seq;
    uint64_t gen;
    uint64_t tag;
    uint8_t type;
    uint8_t node;
    uint8_t port;
    uint8_t link;
    uint8_t dir;
    uint16_t len;
    uint8_t frame[MGR_MAX_FRAME];
};

struct sim_clock {
    int64_t drift_ppb;
    int64_t adj_ppb;
    int64_t initial_offset_ns;
    int64_t offset_ns;
    uint64_t ref_ns;
    int frozen;
    int64_t frozen_local_ns;
};

struct rx_slot {
    uint16_t len;
    uint16_t read_pos;
    int64_t ts_ns;
    uint8_t data[MGR_MAX_FRAME];
};

struct done_slot {
    uint64_t tag;
    int64_t ts_ns;
};

struct mgr_port {
    uint8_t tx_stage[MGR_MAX_FRAME];
    uint32_t tx_expected;
    uint32_t tx_len;
    uint64_t tx_tag;
    int tx_active;
    struct rx_slot rx[MGR_RX_DEPTH];
    unsigned rx_head;
    unsigned rx_count;
    struct done_slot done[MGR_DONE_DEPTH];
    unsigned done_head;
    unsigned done_count;
};

struct mgr_vm {
    struct mgr *mgr;
    unsigned id;
    int vm_fd;
    int vcpu_fd;
    int run_size;
    struct kvm_run *run;
    uint8_t *ram;
    uint64_t entry;
    struct sim_clock clock;
    struct mgr_port ports[MGR_PORT_COUNT];
    char log[1024];
    size_t log_len;
    uint8_t cov[MGR_COV_CAPACITY];
    size_t cov_received;
    size_t cov_len;
    int cov_done;
    uint32_t step_lo;
    uint32_t wait_lo;
    uint64_t gen;
    uint64_t wait_gen;
    int down;
    int blocked;
    int done;
};

struct mgr {
    int kvm_fd;
    uint8_t *elf;
    size_t elf_size;
    uint64_t entry;
    struct mgr_vm vms[MGR_NODE_COUNT];
    uint64_t now;
    struct mgr_event *events;
    size_t event_count;
    uint64_t event_seq;
    uint64_t link_free[MGR_LINK_COUNT][2];
    int link_down[MGR_LINK_COUNT];
    uint64_t link_frames[MGR_LINK_COUNT];
    unsigned rr_cursor;
    int stopping;
    int fatal;
};

/* Test hooks. */
void mgr_test_set_fail_after(int successful_calls);
void mgr_test_set_fake_kvm_run(struct kvm_run *run);
void *mgr_malloc(size_t size);
void *mgr_calloc(size_t count, size_t size);
int mgr_open(const char *path, int flags);
int mgr_fstat(int fd, void *st);
ssize_t mgr_read(int fd, void *buf, size_t count);
int mgr_ioctl(int fd, unsigned long request, void *arg);
void *mgr_mmap(size_t length, int prot, int flags, int fd);

void set_error(char *err, size_t cap, const char *fmt, ...);
int valid_elf_header(const Elf64_Ehdr *eh);
int valid_program_headers(const Elf64_Ehdr *eh, size_t image_size);
int valid_elf_segment(const Elf64_Phdr *seg, size_t image_size);
int load_elf_image(uint8_t *ram, const uint8_t *image, size_t image_size,
                   uint64_t *entry, char *err, size_t err_size);
int read_file(const char *path, uint8_t **data, size_t *size, char *err,
              size_t err_size);

int64_t clock_offset_at(const struct sim_clock *clock, uint64_t now);
int64_t clock_local_at(const struct sim_clock *clock, uint64_t now);
void clock_settle(struct sim_clock *clock, uint64_t now);
void clock_step(struct sim_clock *clock, int64_t delta_ns, uint64_t now);
void clock_adjust_freq(struct sim_clock *clock, int32_t ppb, uint64_t now);
void clock_init(struct sim_clock *clock, unsigned node, uint64_t now);
void port_reset(struct mgr_port *port);
void vm_reset_device_state(struct mgr_vm *vm);

int event_less(const struct mgr_event *a, const struct mgr_event *b);
int event_push(struct mgr *mgr, const struct mgr_event *event);
struct mgr_event event_pop(struct mgr *mgr);
void vm_wake(struct mgr_vm *vm);
int any_runnable(const struct mgr *mgr);
int all_active_done(const struct mgr *mgr);
void event_push_rx(struct mgr *mgr, const struct mgr_event *tx_event);
void process_event(struct mgr *mgr, const struct mgr_event *event);
void submit_tx(struct mgr *mgr, struct mgr_vm *vm, unsigned port_index,
               const uint8_t *frame, size_t len, uint64_t tag);
void set_wait(struct mgr *mgr, struct mgr_vm *vm, uint64_t deadline_local);
void log_byte(struct mgr_vm *vm, uint8_t c);
void finish_tx_frame(struct mgr *mgr, struct mgr_vm *vm, unsigned port_index,
                     const uint8_t *frame, size_t len, uint64_t tag);
int handle_port_read(struct mgr_vm *vm, unsigned port_index, uint32_t reg,
                     uint64_t *value, char *err, size_t err_size);
int handle_port_write(struct mgr *mgr, struct mgr_vm *vm, unsigned port_index,
                      uint32_t reg, uint32_t value, char *err, size_t err_size);
int handle_mmio(struct mgr *mgr, struct mgr_vm *vm, uint64_t offset, int is_write,
                uint64_t value, uint64_t *read_value, char *err, size_t err_size);
int step_vm(struct mgr *mgr, struct mgr_vm *vm, char *err, size_t err_size);
int execute_loop(struct mgr *mgr, uint64_t target, char *err, size_t err_size);
int boot_vm(struct mgr *mgr, struct mgr_vm *vm, char *err, size_t err_size);

#endif
