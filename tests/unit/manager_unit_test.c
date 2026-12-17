#define _GNU_SOURCE
#include "src/manager/manager_internal.h"
#include "src/platform/boot.h"

#include <fcntl.h>
#include <linux/kvm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(cond)                                                               \
    do {                                                                          \
        if (!(cond)) {                                                            \
            (void)fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__,          \
                          __LINE__, #cond);                                       \
            failures++;                                                           \
        }                                                                         \
    } while (0)

static struct mgr *fake_mgr(void)
{
    struct mgr *mgr = calloc(1, sizeof(*mgr));
    mgr->events = calloc(MGR_EVENT_CAPACITY, sizeof(mgr->events[0]));
    mgr->kvm_fd = -1;
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        mgr->vms[i].mgr = mgr;
        mgr->vms[i].id = i;
        mgr->vms[i].vm_fd = -1;
        mgr->vms[i].vcpu_fd = -1;
        mgr->vms[i].gen = 1;
        clock_init(&mgr->vms[i].clock, i, 0);
    }
    return mgr;
}

static void free_mgr(struct mgr *mgr)
{
    free(mgr->events);
    free(mgr);
}

static void make_valid_ehdr(Elf64_Ehdr *eh)
{
    memset(eh, 0, sizeof(*eh));
    memcpy(eh->e_ident, ELFMAG, SELFMAG);
    eh->e_ident[EI_CLASS] = ELFCLASS64;
    eh->e_ident[EI_DATA] = ELFDATA2LSB;
    eh->e_type = ET_EXEC;
    eh->e_machine = EM_X86_64;
    eh->e_phentsize = sizeof(Elf64_Phdr);
    eh->e_phnum = 1;
    eh->e_phoff = sizeof(Elf64_Ehdr);
    eh->e_entry = 0x100000;
}

static uint8_t *make_elf_image(size_t *size)
{
    const size_t total = 1024;
    uint8_t *image = calloc(1, total);
    Elf64_Ehdr *eh = (Elf64_Ehdr *)image;
    make_valid_ehdr(eh);
    Elf64_Phdr *ph = (Elf64_Phdr *)(image + sizeof(Elf64_Ehdr));
    ph[0].p_type = PT_LOAD;
    ph[0].p_offset = 512;
    ph[0].p_filesz = 4;
    ph[0].p_memsz = 8;
    ph[0].p_paddr = 0x200000;
    image[512] = 0xaa;
    image[513] = 0xbb;
    image[514] = 0xcc;
    image[515] = 0xdd;
    *size = total;
    return image;
}

static void test_elf_validation(void)
{
    Elf64_Ehdr eh;
    make_valid_ehdr(&eh);
    CHECK(valid_elf_header(&eh) == 1);
    eh.e_ident[0] = 0;
    CHECK(valid_elf_header(&eh) == 0);
    make_valid_ehdr(&eh);
    eh.e_ident[EI_CLASS] = ELFCLASS32;
    CHECK(valid_elf_header(&eh) == 0);
    make_valid_ehdr(&eh);
    eh.e_ident[EI_DATA] = ELFDATA2MSB;
    CHECK(valid_elf_header(&eh) == 0);
    make_valid_ehdr(&eh);
    eh.e_type = ET_DYN;
    CHECK(valid_elf_header(&eh) == 0);
    make_valid_ehdr(&eh);
    eh.e_machine = EM_386;
    CHECK(valid_elf_header(&eh) == 0);
    make_valid_ehdr(&eh);
    eh.e_phentsize = sizeof(Elf64_Phdr) - 1;
    CHECK(valid_elf_header(&eh) == 0);

    make_valid_ehdr(&eh);
    CHECK(valid_program_headers(&eh, 1024) == 1);
    eh.e_phnum = 0;
    CHECK(valid_program_headers(&eh, 1024) == 0);
    eh.e_phnum = 1;
    eh.e_phoff = 1025;
    CHECK(valid_program_headers(&eh, 1024) == 0);
    eh.e_phoff = 1000;
    CHECK(valid_program_headers(&eh, 1024) == 0);

    Elf64_Phdr ph;
    memset(&ph, 0, sizeof(ph));
    ph.p_offset = 0;
    ph.p_filesz = 4;
    ph.p_memsz = 8;
    ph.p_paddr = 0x200000;
    CHECK(valid_elf_segment(&ph, 1024) == 1);
    ph.p_filesz = 9;
    CHECK(valid_elf_segment(&ph, 1024) == 0);
    ph.p_filesz = 4;
    ph.p_offset = 2048;
    CHECK(valid_elf_segment(&ph, 1024) == 0);
    ph.p_offset = 1022;
    CHECK(valid_elf_segment(&ph, 1024) == 0);
    ph.p_offset = 0;
    ph.p_paddr = MGR_RAM_SIZE + 1;
    CHECK(valid_elf_segment(&ph, 1024) == 0);
    ph.p_paddr = MGR_RAM_SIZE - 4;
    ph.p_memsz = 8;
    CHECK(valid_elf_segment(&ph, 1024) == 0);
}

static void test_load_elf_image(void)
{
    uint8_t *ram = calloc(1, MGR_RAM_SIZE);
    uint8_t *image = NULL;
    size_t size = 0;
    uint64_t entry = 0;
    char err[128];

    image = make_elf_image(&size);
    CHECK(load_elf_image(ram, image, sizeof(Elf64_Ehdr) - 1, &entry, err, sizeof(err)) != 0);
    Elf64_Ehdr *eh = (Elf64_Ehdr *)image;
    eh->e_type = ET_DYN;
    CHECK(load_elf_image(ram, image, size, &entry, err, sizeof(err)) != 0);
    eh->e_type = ET_EXEC;
    eh->e_phnum = 0;
    CHECK(load_elf_image(ram, image, size, &entry, err, sizeof(err)) != 0);
    eh->e_phnum = 3;
    Elf64_Phdr *ph = (Elf64_Phdr *)(image + sizeof(Elf64_Ehdr));
    memset(ph, 0, 3 * sizeof(*ph));
    ph[0].p_type = PT_NOTE; /* skipped */
    ph[0].p_offset = 512;
    ph[1].p_type = PT_LOAD; /* zero memsz skipped */
    ph[1].p_memsz = 0;
    ph[2].p_type = PT_LOAD;
    ph[2].p_offset = 512;
    ph[2].p_filesz = 4;
    ph[2].p_memsz = 8;
    ph[2].p_paddr = 0x200000;
    CHECK(load_elf_image(ram, image, size, &entry, err, sizeof(err)) == 0);
    CHECK(entry == 0x100000);
    CHECK(ram[0x200000] == 0xaa && ram[0x200003] == 0xdd);
    CHECK(ram[0x200004] == 0 && ram[0x200007] == 0);
    /* Segment with no BSS tail takes the other branch of the zero-fill. */
    ph[2].p_memsz = ph[2].p_filesz;
    CHECK(load_elf_image(ram, image, size, &entry, err, sizeof(err)) == 0);
    ph[2].p_memsz = MGR_RAM_SIZE;
    CHECK(load_elf_image(ram, image, size, &entry, err, sizeof(err)) != 0);
    free(image);
    free(ram);
}

static void write_temp(const char *path, const void *data, size_t len)
{
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC, 0600);
    CHECK(fd >= 0);
    if (len > 0) {
        CHECK(write(fd, data, len) == (ssize_t)len);
    }
    (void)close(fd);
}

static void test_read_file(void)
{
    char err[128];
    uint8_t *data = NULL;
    size_t size = 0;
    char path[] = "mgr_unit_tmp_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    (void)close(fd);
    const char payload[] = "hello manager";
    write_temp(path, payload, sizeof(payload));
    CHECK(read_file(path, &data, &size, err, sizeof(err)) == 0);
    CHECK(size == sizeof(payload));
    CHECK(memcmp(data, payload, sizeof(payload)) == 0);
    free(data);

    CHECK(read_file("does-not-exist-safe-ptp", &data, &size, err, sizeof(err)) != 0);
    CHECK(read_file("/dev/null", &data, &size, err, sizeof(err)) != 0);
    CHECK(read_file(".", &data, &size, err, sizeof(err)) != 0);

    /* Sparse file larger than the accepted ELF limit. */
    fd = open(path, O_WRONLY | O_TRUNC);
    CHECK(fd >= 0);
    CHECK(ftruncate(fd, (off_t)(17u * 1024u * 1024u)) == 0);
    (void)close(fd);
    CHECK(read_file(path, &data, &size, err, sizeof(err)) != 0);

    CHECK(unlink(path) == 0);
}

static void test_set_error(void)
{
    char err[8];
    set_error(NULL, 0, "ignored %d", 1);
    set_error(err, sizeof(err), "x=%d", 42);
    CHECK(strcmp(err, "x=42") == 0);
}

static void test_clocks(void)
{
    struct sim_clock clock;

    memset(&clock, 0, sizeof(clock));
    clock.drift_ppb = 1000;
    clock.adj_ppb = 500;
    clock.offset_ns = 100;
    clock.ref_ns = 0;
    CHECK(clock_local_at(&clock, 0) == 100);
    CHECK(clock_offset_at(&clock, 2000000000ULL) == 100 + 3000);
    CHECK(clock_local_at(&clock, 2000000000ULL) == 2000003100);
    clock_step(&clock, 50, 1000000000ULL);
    CHECK(clock.ref_ns == 1000000000ULL);
    CHECK(clock.offset_ns == 100 + 1500 + 50);
    clock_adjust_freq(&clock, -2000, 1000000000ULL);
    CHECK(clock.adj_ppb == -2000);
    CHECK(clock_offset_at(&clock, 3000000000ULL) == clock.offset_ns - 2000);

    clock.frozen = 1;
    clock.frozen_local_ns = 777;
    CHECK(clock_local_at(&clock, 999) == 777);
    CHECK(clock_offset_at(&clock, 999) == 0);
    clock_settle(&clock, 1000);
    CHECK(clock.ref_ns == 1000000000ULL); /* frozen settle is a no-op */
    clock_step(&clock, 1, 1000); /* settle no-op, phase still adjusted */
    clock_adjust_freq(&clock, 5, 1000);

    clock_init(&clock, 1, 123);
    CHECK(clock.ref_ns == 123);
    CHECK(clock.offset_ns == 500000);
    CHECK(clock.drift_ppb == 100000);
    CHECK(clock.adj_ppb == 0);
    CHECK(clock.frozen == 0);
}

static struct mgr_event event_at(uint64_t time, uint64_t seq)
{
    struct mgr_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.time = time;
    ev.seq = seq;
    return ev;
}

static void test_events(void)
{
    struct mgr *mgr = fake_mgr();
    struct mgr_event a = event_at(10, 2);
    struct mgr_event b = event_at(10, 1);
    struct mgr_event c = event_at(5, 3);

    CHECK(event_less(&b, &a) == 1);
    CHECK(event_less(&a, &b) == 0);
    CHECK(event_less(&c, &a) == 1);
    CHECK(event_less(&a, &c) == 0);

    CHECK(event_push(mgr, &a) == 0);
    CHECK(event_push(mgr, &b) == 0);
    CHECK(event_push(mgr, &c) == 0);
    CHECK(mgr->event_count == 3);
    struct mgr_event out = event_pop(mgr);
    CHECK(out.time == 5);
    out = event_pop(mgr);
    CHECK(out.seq == 0);
    out = event_pop(mgr);
    CHECK(out.seq == 1);
    CHECK(mgr->event_count == 0);

    /* Heap sift-down variants. */
    mgr->event_count = 4;
    mgr->events[0] = event_at(10, 0);
    mgr->events[1] = event_at(20, 1);
    mgr->events[2] = event_at(30, 2);
    mgr->events[3] = event_at(40, 3);
    out = event_pop(mgr);
    CHECK(out.time == 10);
    CHECK(mgr->events[0].time == 20);

    mgr->event_count = 4;
    mgr->events[0] = event_at(10, 0);
    mgr->events[1] = event_at(30, 1);
    mgr->events[2] = event_at(20, 2);
    mgr->events[3] = event_at(40, 3);
    out = event_pop(mgr);
    CHECK(out.time == 10);
    CHECK(mgr->events[0].time == 20);

    mgr->event_count = 2;
    mgr->events[0] = event_at(10, 0);
    mgr->events[1] = event_at(20, 1);
    out = event_pop(mgr);
    CHECK(out.time == 10);
    CHECK(mgr->events[0].time == 20);

    mgr->event_count = MGR_EVENT_CAPACITY;
    CHECK(event_push(mgr, &a) != 0);
    CHECK(mgr->fatal == 1);
    free_mgr(mgr);
}

static void test_run_state_helpers(void)
{
    struct mgr *mgr = fake_mgr();

    CHECK(any_runnable(mgr) == 1);
    CHECK(all_active_done(mgr) == 0);
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        mgr->vms[i].done = 1;
    }
    CHECK(any_runnable(mgr) == 0);
    CHECK(all_active_done(mgr) == 1);
    mgr->vms[1].done = 0;
    mgr->vms[1].blocked = 1;
    CHECK(any_runnable(mgr) == 0);
    CHECK(all_active_done(mgr) == 0);
    mgr->vms[1].blocked = 0;
    CHECK(any_runnable(mgr) == 1);
    mgr->vms[1].down = 1;
    CHECK(any_runnable(mgr) == 0);
    CHECK(all_active_done(mgr) == 1);
    mgr->vms[1].down = 0;
    mgr->vms[1].done = 1;
    vm_wake(&mgr->vms[0]);
    CHECK(mgr->vms[0].wait_gen == 0);
    mgr->vms[0].blocked = 1;
    vm_wake(&mgr->vms[0]);
    CHECK(mgr->vms[0].blocked == 0);
    CHECK(mgr->vms[0].wait_gen == 1);
    free_mgr(mgr);
}

static void test_device_reset_and_log(void)
{
    struct mgr_vm vm;
    memset(&vm, 0, sizeof(vm));
    vm.log_len = 5;
    vm.cov_received = 7;
    vm.wait_gen = 9;
    vm.step_lo = 3;
    vm.blocked = 1;
    vm_reset_device_state(&vm);
    CHECK(vm.log_len == 0 && vm.log[0] == '\0');
    CHECK(vm.cov_received == 0 && vm.cov_len == 0 && vm.cov_done == 0);
    CHECK(vm.blocked == 0 && vm.wait_gen == 10 && vm.step_lo == 0);
    for (unsigned i = 0; i < sizeof(vm.log) - 1u; i++) {
        log_byte(&vm, (uint8_t)('a' + (i % 26u)));
    }
    CHECK(vm.log_len == sizeof(vm.log) - 1u);
    CHECK(vm.log[vm.log_len] == '\0');
    unsigned before = (unsigned)vm.log_len;
    log_byte(&vm, 'Z');
    CHECK(vm.log_len == before);
    CHECK(vm.log[before] == '\0');
}

static void test_process_events(void)
{
    struct mgr *mgr = fake_mgr();
    struct mgr_vm *vm = &mgr->vms[0];
    struct mgr_event ev;

    /* WAIT_TIMER variants. */
    vm->blocked = 1;
    vm->wait_gen = 4;
    ev = event_at(10, 0);
    ev.type = EV_WAIT_TIMER;
    ev.node = 0;
    ev.gen = 3;
    process_event(mgr, &ev);
    CHECK(vm->blocked == 1);
    ev.gen = 4;
    process_event(mgr, &ev);
    CHECK(vm->blocked == 0);

    /* TX_START: down, stale generation, completion queue full, completion
     * without link, and regular completion plus RX scheduling. */
    struct mgr_event tx = event_at(10, 0);
    tx.type = EV_TX_START;
    tx.node = 0;
    tx.port = 0;
    tx.link = 0;
    tx.dir = 0;
    tx.gen = 1;
    tx.tag = 0x1234;
    tx.len = 4;
    tx.frame[0] = 0xde;
    tx.frame[1] = 0xad;
    tx.frame[2] = 0xbe;
    tx.frame[3] = 0xef;

    vm->down = 1;
    process_event(mgr, &tx);
    CHECK(vm->ports[0].done_count == 0);
    vm->down = 0;
    tx.gen = 2;
    process_event(mgr, &tx);
    CHECK(vm->ports[0].done_count == 0);

    tx.gen = 1;
    vm->blocked = 1;
    vm->wait_gen = 7;
    mgr->now = 100;
    process_event(mgr, &tx);
    CHECK(vm->ports[0].done_count == 1);
    CHECK(vm->ports[0].done[0].tag == 0x1234);
    CHECK(vm->ports[0].done[0].ts_ns ==
          (int64_t)(100 + clock_local_at(&vm->clock, 100) - 100));
    CHECK(vm->blocked == 0);
    CHECK(mgr->link_frames[0] == 1);
    CHECK(mgr->event_count == 1);
    struct mgr_event rx = mgr->events[0];
    CHECK(rx.type == EV_RX);
    CHECK(rx.time == 100 + MGR_PROPAGATION_NS);
    CHECK(rx.node == 1 && rx.port == 1 && rx.link == 0);
    CHECK(rx.len == 4 && rx.frame[3] == 0xef);

    /* Link down still completes locally, but does not reach the wire. */
    mgr->link_down[0] = 1;
    vm->ports[0].done_count = 0;
    process_event(mgr, &tx);
    CHECK(vm->ports[0].done_count == 1);
    CHECK(mgr->link_frames[0] == 1);
    CHECK(mgr->event_count == 1);
    mgr->link_down[0] = 0;

    /* Completion queue full is fatal. */
    vm->ports[0].done_count = MGR_DONE_DEPTH;
    mgr->fatal = 0;
    process_event(mgr, &tx);
    CHECK(mgr->fatal == 1);
    vm->ports[0].done_count = 0;
    mgr->fatal = 0;

    /* RX event variants: link down, node down, stale gen, full queue, normal. */
    memset(&ev, 0, sizeof(ev));
    ev.type = EV_RX;
    ev.node = 1;
    ev.port = 1;
    ev.link = 0;
    ev.gen = 1;
    ev.len = 3;
    ev.frame[0] = 1;
    ev.frame[1] = 2;
    ev.frame[2] = 3;
    mgr->event_count = 0;
    mgr->link_down[0] = 1;
    process_event(mgr, &ev);
    CHECK(mgr->vms[1].ports[1].rx_count == 0);
    mgr->link_down[0] = 0;
    mgr->vms[1].down = 1;
    process_event(mgr, &ev);
    CHECK(mgr->vms[1].ports[1].rx_count == 0);
    mgr->vms[1].down = 0;
    ev.gen = 2;
    process_event(mgr, &ev);
    CHECK(mgr->vms[1].ports[1].rx_count == 0);
    ev.gen = 1;
    mgr->vms[1].ports[1].rx_count = MGR_RX_DEPTH;
    process_event(mgr, &ev);
    CHECK(mgr->vms[1].ports[1].rx_count == MGR_RX_DEPTH);
    mgr->vms[1].ports[1].rx_count = 0;
    mgr->vms[1].blocked = 1;
    mgr->now = 200;
    process_event(mgr, &ev);
    CHECK(mgr->vms[1].ports[1].rx_count == 1);
    CHECK(mgr->vms[1].ports[1].rx[0].len == 3);
    CHECK(mgr->vms[1].ports[1].rx[0].data[2] == 3);
    CHECK(mgr->vms[1].blocked == 0);
    free_mgr(mgr);
}

static void test_submit_tx_and_wait(void)
{
    struct mgr *mgr = fake_mgr();
    struct mgr_vm *vm = &mgr->vms[1];
    uint8_t frame[4] = { 1, 2, 3, 4 };

    mgr->now = 1000;
    mgr->link_free[1][0] = 500; /* past: start now */
    submit_tx(mgr, vm, 0, frame, sizeof(frame), 77);
    CHECK(mgr->event_count == 1);
    struct mgr_event ev = event_pop(mgr);
    CHECK(ev.time == 1000);
    CHECK(ev.type == EV_TX_START && ev.node == 1 && ev.port == 0);
    CHECK(ev.link == 1 && ev.dir == 0 && ev.tag == 77 && ev.len == 4);
    CHECK(mgr->link_free[1][0] == 1000 + MGR_SERIALIZATION_NS);

    mgr->now = 1050;
    mgr->link_free[1][0] = 5000; /* future: queued after previous */
    submit_tx(mgr, vm, 0, frame, sizeof(frame), 78);
    ev = event_pop(mgr);
    CHECK(ev.time == 5000);
    CHECK(mgr->link_free[1][0] == 5000 + MGR_SERIALIZATION_NS);
    mgr->event_count = 0;

    /* Wait behavior: past deadline does not block. */
    vm->clock.frozen = 0;
    vm->clock.drift_ppb = 0;
    vm->clock.adj_ppb = 0;
    vm->clock.offset_ns = 0;
    vm->clock.ref_ns = 0;
    mgr->now = 1000;
    vm->blocked = 0;
    set_wait(mgr, vm, 500);
    CHECK(vm->blocked == 0);
    CHECK(mgr->event_count == 0);

    set_wait(mgr, vm, 1000 + 1000);
    CHECK(vm->blocked == 1);
    CHECK(mgr->event_count == 1);
    ev = event_pop(mgr);
    CHECK(ev.type == EV_WAIT_TIMER && ev.time == 2000);
    CHECK(ev.node == 1);

    /* Huge deadline is clamped to 2^40 ns. */
    vm->blocked = 0;
    set_wait(mgr, vm, UINT64_MAX);
    CHECK(vm->blocked == 1);
    ev = event_pop(mgr);
    CHECK(ev.time == 1000 + (1ULL << 40));
    free_mgr(mgr);
}

static void init_port_with_values(struct mgr_port *port)
{
    memset(port, 0, sizeof(*port));
    port->rx_count = 1;
    port->rx_head = 0;
    port->rx[0].len = 6;
    port->rx[0].read_pos = 0;
    port->rx[0].ts_ns = 0x1122334455667788LL;
    for (unsigned i = 0; i < 6; i++) {
        port->rx[0].data[i] = (uint8_t)(0x10 + i);
    }
    port->done_count = 1;
    port->done_head = 0;
    port->done[0].tag = 0xaabbccddeeff0011ULL;
    port->done[0].ts_ns = 0x0102030405060708LL;
}

static void test_port_reads(void)
{
    struct mgr_vm *vm = calloc(1, sizeof(*vm));
    char err[128];
    uint64_t value = 0;

    /* Empty port: every completion/RX read returns zero. */
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_COUNT, &value, err, sizeof(err)) == 0);
    CHECK(value == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_TAG_LO, &value, err, sizeof(err)) == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_TAG_HI, &value, err, sizeof(err)) == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_TS_LO, &value, err, sizeof(err)) == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_TS_HI, &value, err, sizeof(err)) == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_AVAILABLE, &value, err, sizeof(err)) == 0);
    CHECK(value == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_TS_LO, &value, err, sizeof(err)) == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_TS_HI, &value, err, sizeof(err)) == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_LEN, &value, err, sizeof(err)) == 0);
    CHECK(value == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_DATA, &value, err, sizeof(err)) == 0);
    CHECK(value == 0);

    init_port_with_values(&vm->ports[0]);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_COUNT, &value, err, sizeof(err)) == 0);
    CHECK(value == 1);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_TAG_LO, &value, err, sizeof(err)) == 0);
    CHECK(value == 0xeeff0011U);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_TAG_HI, &value, err, sizeof(err)) == 0);
    CHECK(value == 0xaabbccddU);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_TS_LO, &value, err, sizeof(err)) == 0);
    CHECK(value == 0x05060708U);
    CHECK(handle_port_read(vm, 0, PTP_PREG_TX_DONE_TS_HI, &value, err, sizeof(err)) == 0);
    CHECK(value == 0x01020304U);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_AVAILABLE, &value, err, sizeof(err)) == 0);
    CHECK(value == 1);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_TS_LO, &value, err, sizeof(err)) == 0);
    CHECK(value == 0x55667788U);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_TS_HI, &value, err, sizeof(err)) == 0);
    CHECK(value == 0x11223344U);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_LEN, &value, err, sizeof(err)) == 0);
    CHECK(value == 6);
    /* First word: 4 bytes, no pop. */
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_DATA, &value, err, sizeof(err)) == 0);
    CHECK(value == 0x13121110U);
    CHECK(vm->ports[0].rx_count == 1);
    /* Second word: 2 bytes plus zero padding, then pop. */
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_DATA, &value, err, sizeof(err)) == 0);
    CHECK(value == 0x00001514U);
    CHECK(vm->ports[0].rx_count == 0);
    CHECK(handle_port_read(vm, 0, PTP_PREG_RX_AVAILABLE, &value, err, sizeof(err)) == 0);
    CHECK(value == 0);
    CHECK(handle_port_read(vm, 0, 0x80, &value, err, sizeof(err)) != 0);
    free(vm);
}

static void test_port_writes(void)
{
    struct mgr *mgr = fake_mgr();
    struct mgr_vm *vm = &mgr->vms[0];
    char err[128];

    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_BEGIN, 0, err, sizeof(err)) == 0);
    CHECK(vm->ports[0].tx_active == 0);
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_BEGIN, MGR_MAX_FRAME + 1, err,
                            sizeof(err)) == 0);
    CHECK(vm->ports[0].tx_active == 0);
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_DATA, 0x11223344, err, sizeof(err)) == 0);
    CHECK(vm->ports[0].tx_active == 0);

    /* Tag is assembled from two writes; a 2-byte frame completes on first word. */
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_BEGIN, 2, err, sizeof(err)) == 0);
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_TAG_LO, 0x55667788U, err, sizeof(err)) == 0);
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_TAG_HI, 0x11223344U, err, sizeof(err)) == 0);
    CHECK(vm->ports[0].tx_active == 1);
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_DATA, 0xaabb, err, sizeof(err)) == 0);
    CHECK(vm->ports[0].tx_active == 0);
    CHECK(mgr->event_count == 1);
    struct mgr_event ev = event_pop(mgr);
    CHECK(ev.type == EV_TX_START);
    CHECK(ev.tag == 0x1122334455667788ULL);
    CHECK(ev.len == 2);
    CHECK(ev.frame[0] == 0xbb && ev.frame[1] == 0xaa);

    /* Partial frame write does not emit yet; last word completes it. */
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_BEGIN, 5, err, sizeof(err)) == 0);
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_DATA, 0x04030201, err, sizeof(err)) == 0);
    CHECK(mgr->event_count == 0);
    CHECK(vm->ports[0].tx_active == 1);
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_DATA, 0x0605, err, sizeof(err)) == 0);
    CHECK(mgr->event_count == 1);
    ev = event_pop(mgr);
    CHECK(ev.len == 5);
    CHECK(ev.frame[3] == 0x04 && ev.frame[4] == 0x05);

    /* Completion pop with empty and non-empty queues. */
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_DONE_POP, 1, err, sizeof(err)) == 0);
    vm->ports[0].done_count = 2;
    vm->ports[0].done_head = 0;
    CHECK(handle_port_write(mgr, vm, 0, PTP_PREG_TX_DONE_POP, 1, err, sizeof(err)) == 0);
    CHECK(vm->ports[0].done_count == 1 && vm->ports[0].done_head == 1);
    CHECK(handle_port_write(mgr, vm, 0, 0x80, 1, err, sizeof(err)) != 0);
    free_mgr(mgr);
}

static void test_global_mmio(void)
{
    struct mgr *mgr = fake_mgr();
    struct mgr_vm *vm = &mgr->vms[0];
    uint64_t value = 0;
    char err[128];

    vm->clock.offset_ns = 0;
    vm->clock.ref_ns = 0;
    vm->clock.drift_ppb = 0;
    vm->clock.adj_ppb = 0;
    mgr->now = 0x100000002ULL;

    CHECK(handle_mmio(mgr, vm, PTP_REG_LOG, 1, 'x', &value, err, sizeof(err)) == 0);
    CHECK(vm->log_len == 1 && vm->log[0] == 'x');
    CHECK(handle_mmio(mgr, vm, PTP_REG_WAIT_LO, 1, 0x11223344U, &value, err, sizeof(err)) == 0);
    CHECK(vm->wait_lo == 0x11223344U);
    CHECK(handle_mmio(mgr, vm, PTP_REG_WAIT_HI, 1, 0, &value, err, sizeof(err)) == 0);
    CHECK(vm->blocked == 0); /* deadline in the past */
    CHECK(handle_mmio(mgr, vm, PTP_REG_STEP_LO, 1, 0xffffffffU, &value, err, sizeof(err)) == 0);
    CHECK(handle_mmio(mgr, vm, PTP_REG_STEP_HI, 1, 0xffffffffU, &value, err, sizeof(err)) == 0);
    CHECK(clock_offset_at(&vm->clock, mgr->now) == -1);
    CHECK(handle_mmio(mgr, vm, PTP_REG_FREQ_ADJ, 1, (uint32_t)-50, &value, err, sizeof(err)) == 0);
    CHECK(vm->clock.adj_ppb == -50);

    /* Coverage data until full, then extra data ignored; declared length
     * larger than received is ignored. */
    vm->cov_received = MGR_COV_CAPACITY - 2u;
    CHECK(handle_mmio(mgr, vm, PTP_REG_COV_DATA, 1, 0, &value, err, sizeof(err)) == 0);
    CHECK(vm->cov_received == MGR_COV_CAPACITY - 2u);
    vm->cov_received = 0;
    CHECK(handle_mmio(mgr, vm, PTP_REG_COV_DATA, 1, 0x04030201, &value, err, sizeof(err)) == 0);
    CHECK(vm->cov_received == 4 && vm->cov[0] == 1 && vm->cov[3] == 4);
    CHECK(handle_mmio(mgr, vm, PTP_REG_COV_DONE, 1, 5, &value, err, sizeof(err)) == 0);
    CHECK(vm->cov_done == 0);
    CHECK(handle_mmio(mgr, vm, PTP_REG_COV_DONE, 1, 3, &value, err, sizeof(err)) == 0);
    CHECK(vm->cov_done == 1 && vm->cov_len == 3);

    /* Reads. */
    CHECK(handle_mmio(mgr, vm, PTP_REG_TIME_LO, 0, 0, &value, err, sizeof(err)) == 0);
    CHECK(value == (uint32_t)(mgr->now + clock_offset_at(&vm->clock, mgr->now)));
    CHECK(handle_mmio(mgr, vm, PTP_REG_TIME_HI, 0, 0, &value, err, sizeof(err)) == 0);
    CHECK(value == (uint32_t)((mgr->now + clock_offset_at(&vm->clock, mgr->now)) >> 32));
    CHECK(handle_mmio(mgr, vm, PTP_REG_COV_SIZE, 0, 0, &value, err, sizeof(err)) == 0);
    CHECK(value == MGR_COV_CAPACITY);
    CHECK(handle_mmio(mgr, vm, PTP_REG_CTRL, 0, 0, &value, err, sizeof(err)) == 0);
    CHECK(value == 0);
    mgr->stopping = 1;
    CHECK(handle_mmio(mgr, vm, PTP_REG_CTRL, 0, 0, &value, err, sizeof(err)) == 0);
    CHECK(value == 1);

    /* Port region dispatch. */
    CHECK(handle_mmio(mgr, vm, PTP_PORT_REGION_BASE + PTP_PREG_TX_DONE_COUNT, 0, 0,
                      &value, err, sizeof(err)) == 0);
    CHECK(value == 0);
    CHECK(handle_mmio(mgr, vm,
                      PTP_PORT_REGION_BASE + PTP_PORT_REGION_SIZE + PTP_PREG_TX_BEGIN,
                      1, 0, &value, err, sizeof(err)) == 0);
    CHECK(handle_mmio(mgr, vm, 0x300, 0, 0, &value, err, sizeof(err)) != 0);

    /* Unknown global accesses fail. 0x1000 is above the device window but
     * still exercises the port-region range check's upper bound. */
    CHECK(handle_mmio(mgr, vm, 0x80, 0, 0, &value, err, sizeof(err)) != 0);
    CHECK(handle_mmio(mgr, vm, 0x80, 1, 0, &value, err, sizeof(err)) != 0);
    CHECK(handle_mmio(mgr, vm, 0x1000, 0, 0, &value, err, sizeof(err)) != 0);

    /* Shutdown. */
    vm->blocked = 1;
    CHECK(handle_mmio(mgr, vm, PTP_REG_SHUTDOWN, 1, 1, &value, err, sizeof(err)) == 0);
    CHECK(vm->done == 1 && vm->blocked == 0);
    free_mgr(mgr);
}

static void test_public_api_guards(void)
{
    struct mgr *mgr = fake_mgr();
    char err[128];
    uint64_t value = 0;

    mgr_destroy(NULL);
    CHECK(mgr_now(mgr) == 0);
    mgr_set_link_down(mgr, 0, 1);
    CHECK(mgr->link_down[0] == 1);
    mgr_set_link_down(mgr, 0, 0);
    CHECK(mgr->link_down[0] == 0);
    mgr_set_link_down(mgr, 99, 1); /* ignored */

    CHECK(mgr_fail_node(mgr, 9) < 0);
    CHECK(mgr_fail_node(mgr, 0) == 0);
    mgr->now = 100;
    CHECK(mgr_fail_node(mgr, 0) == 0); /* already failed: frozen time stays */
    CHECK(mgr->vms[0].clock.frozen == 1);

    CHECK(mgr_recover_node(mgr, 9, err, sizeof(err)) < 0);
    CHECK(mgr_recover_node(mgr, 1, err, sizeof(err)) < 0); /* not failed */

    CHECK(mgr_node_time(mgr, 9, &value) < 0);
    mgr->vms[1].clock.offset_ns = -1000;
    mgr->vms[1].clock.ref_ns = mgr->now;
    CHECK(mgr_node_time(mgr, 1, &value) < 0);
    mgr->vms[1].clock.offset_ns = 50;
    CHECK(mgr_node_time(mgr, 1, &value) == 0);
    CHECK(value == 150);

    CHECK(mgr_link_frames(mgr, 9) == 0);
    mgr->link_frames[0] = 7;
    CHECK(mgr_link_frames(mgr, 0) == 7);

    CHECK(mgr_guest_coverage(mgr, 9, &value) == NULL);
    CHECK(mgr_guest_coverage(mgr, 0, &value) == NULL);
    CHECK(value == 0);
    mgr->vms[0].cov_done = 1;
    mgr->vms[0].cov_len = 5;
    const uint8_t *cov = mgr_guest_coverage(mgr, 0, &value);
    CHECK(cov == mgr->vms[0].cov);
    CHECK(value == 5);

    CHECK(strcmp(mgr_guest_log(mgr, 9), "") == 0);
    CHECK(mgr_guest_log(mgr, 0) == mgr->vms[0].log);

    mgr->stopping = 1;
    CHECK(mgr_run_until(mgr, 1000, err, sizeof(err)) < 0);
    mgr->stopping = 0;
    mgr->now = 100;
    CHECK(mgr_run_until(mgr, 50, err, sizeof(err)) < 0);

    /* Stopping with all nodes failed completes without running a vCPU. */
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        mgr->vms[i].down = 1;
        mgr->vms[i].done = 0;
    }
    CHECK(mgr_stop(mgr, err, sizeof(err)) == 0);
    free_mgr(mgr);

    /* An active guest that is already done takes the non-blocked stop path. */
    mgr = fake_mgr();
    mgr->vms[0].done = 1;
    mgr->vms[0].blocked = 0;
    mgr->vms[1].down = 1;
    mgr->vms[2].down = 1;
    CHECK(mgr_stop(mgr, err, sizeof(err)) == 0);
    CHECK(mgr->stopping == 1);
    free_mgr(mgr);
}

static void test_step_vm_with_fake_run(void)
{
    struct mgr *mgr = fake_mgr();
    struct mgr_vm *vm = &mgr->vms[0];
    struct kvm_run run;
    char err[128];

    memset(&run, 0, sizeof(run));
    vm->run = &run;
    vm->blocked = 0;
    vm->down = 0;
    vm->done = 0;
    mgr_test_set_fake_kvm_run(&run);

    /* A non-KVM_RUN ioctl while the fake run is installed still goes to the
     * real syscall wrapper. */
    CHECK(mgr_ioctl(-1, KVM_GET_API_VERSION, NULL) < 0);

    /* KVM_RUN failure via injected error is tested separately; fake run
     * returns success and lets us choose the exit reason. */
    run.exit_reason = KVM_EXIT_HLT;
    CHECK(step_vm(mgr, vm, err, sizeof(err)) < 0);

    run.exit_reason = KVM_EXIT_MMIO;
    run.mmio.len = 2;
    CHECK(step_vm(mgr, vm, err, sizeof(err)) < 0);

    run.mmio.len = 4;
    run.mmio.phys_addr = PTP_DEV_BASE - 1;
    CHECK(step_vm(mgr, vm, err, sizeof(err)) < 0);
    run.mmio.phys_addr = PTP_DEV_BASE + PTP_DEV_WINDOW_SIZE;
    CHECK(step_vm(mgr, vm, err, sizeof(err)) < 0);
    run.mmio.phys_addr = PTP_DEV_BASE + 0x80; /* unknown global register */
    run.mmio.is_write = 0;
    CHECK(step_vm(mgr, vm, err, sizeof(err)) < 0);

    /* Valid write (LOG) and read (COV_SIZE). */
    run.mmio.phys_addr = PTP_DEV_BASE + PTP_REG_LOG;
    run.mmio.is_write = 1;
    memset(run.mmio.data, 0, sizeof(run.mmio.data));
    run.mmio.data[0] = 'Q';
    CHECK(step_vm(mgr, vm, err, sizeof(err)) == 0);
    CHECK(vm->log_len == 1 && vm->log[0] == 'Q');

    run.mmio.phys_addr = PTP_DEV_BASE + PTP_REG_COV_SIZE;
    run.mmio.is_write = 0;
    memset(run.mmio.data, 0xaa, sizeof(run.mmio.data));
    CHECK(step_vm(mgr, vm, err, sizeof(err)) == 0);
    uint32_t readback = 0;
    memcpy(&readback, run.mmio.data, 4);
    CHECK(readback == MGR_COV_CAPACITY);
    CHECK(run.mmio.data[4] == 0);

    /* KVM_RUN failure path. */
    mgr_test_set_fake_kvm_run(NULL);
    CHECK(step_vm(mgr, vm, err, sizeof(err)) < 0);
    free_mgr(mgr);
}

static void test_execute_loop_guards(void)
{
    struct mgr *mgr = fake_mgr();
    char err[128];
    struct mgr_event ev = event_at(5, 0);

    /* Due event processing sets fatal. */
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        mgr->vms[i].blocked = 1;
    }
    mgr->now = 10;
    ev.type = EV_TX_START;
    ev.node = 0;
    ev.port = 0;
    ev.link = 0;
    ev.gen = 1;
    mgr->vms[0].ports[0].done_count = MGR_DONE_DEPTH;
    CHECK(event_push(mgr, &ev) == 0);
    CHECK(execute_loop(mgr, 20, err, sizeof(err)) < 0);
    free_mgr(mgr);

    /* Step failure propagates out. */
    mgr = fake_mgr();
    struct kvm_run run;
    memset(&run, 0, sizeof(run));
    run.exit_reason = KVM_EXIT_HLT;
    mgr->vms[0].run = &run;
    mgr->now = 10;
    mgr_test_set_fake_kvm_run(&run);
    CHECK(execute_loop(mgr, 20, err, sizeof(err)) < 0);
    mgr_test_set_fake_kvm_run(NULL);
    free_mgr(mgr);

    /* Stopping with active guest blocked and no events is an error. */
    mgr = fake_mgr();
    mgr->vms[0].blocked = 1;
    mgr->vms[1].down = 1;
    mgr->vms[2].down = 1;
    mgr->stopping = 1;
    mgr->now = 10;
    CHECK(execute_loop(mgr, 10, err, sizeof(err)) < 0);
    free_mgr(mgr);

    /* Non-stopping advance with no events and no runnable vCPUs jumps
     * directly to the target time. */
    mgr = fake_mgr();
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        mgr->vms[i].blocked = 1;
    }
    mgr->now = 10;
    CHECK(execute_loop(mgr, 20, err, sizeof(err)) == 0);
    CHECK(mgr->now == 20);
    free_mgr(mgr);

    /* Stopping advances to a future event, wakes the guest, and the fake
     * shutdown MMIO completes the loop. */
    mgr = fake_mgr();
    memset(&run, 0, sizeof(run));
    mgr->vms[0].blocked = 1;
    mgr->vms[0].wait_gen = 3;
    mgr->vms[0].run = &run;
    mgr->vms[1].down = 1;
    mgr->vms[2].down = 1;
    mgr->stopping = 1;
    mgr->now = 10;
    ev = event_at(25, 0);
    ev.type = EV_WAIT_TIMER;
    ev.node = 0;
    ev.gen = 3;
    CHECK(event_push(mgr, &ev) == 0);
    run.exit_reason = KVM_EXIT_MMIO;
    run.mmio.len = 4;
    run.mmio.phys_addr = PTP_DEV_BASE + PTP_REG_SHUTDOWN;
    run.mmio.is_write = 1;
    mgr_test_set_fake_kvm_run(&run);
    CHECK(execute_loop(mgr, 10, err, sizeof(err)) == 0);
    CHECK(mgr->now == 25);
    CHECK(mgr->vms[0].done == 1);
    mgr_test_set_fake_kvm_run(NULL);
    free_mgr(mgr);
}

static void test_create_fault_injection(void)
{
    const char *elf = getenv("GUEST_ELF");
    char err[256];

    if (elf == NULL) {
        (void)fprintf(stderr, "GUEST_ELF not set for manager fault tests\n");
        failures++;
        return;
    }
    unsigned successes = 0;
    for (int n = 0; n <= 120; n++) {
        struct mgr *mgr = NULL;
        mgr_test_set_fail_after(n);
        int rc = mgr_create(elf, &mgr, err, sizeof(err));
        mgr_test_set_fail_after(-1);
        if (rc == 0) {
            successes++;
            mgr_destroy(mgr);
        } else {
            CHECK(mgr == NULL);
        }
    }
    CHECK(successes > 0);
    struct mgr *mgr = NULL;
    CHECK(mgr_create(elf, &mgr, err, sizeof(err)) == 0);
    mgr_destroy(mgr);

    /* Readable file that is not a valid ELF reaches the dry-run loader. */
    char path[] = "mgr_unit_bad_XXXXXX";
    int fd = mkstemp(path);
    CHECK(fd >= 0);
    const char bad[] = { 1, 2, 3, 4 };
    CHECK(write(fd, bad, sizeof(bad)) == (ssize_t)sizeof(bad));
    (void)close(fd);
    CHECK(mgr_create(path, &mgr, err, sizeof(err)) < 0);
    CHECK(unlink(path) == 0);

    /* boot_vm's loader failure branch. */
    mgr = fake_mgr();
    mgr->elf = (uint8_t *)bad;
    mgr->elf_size = 1;
    mgr->vms[0].ram = calloc(1, MGR_RAM_SIZE);
    CHECK(boot_vm(mgr, &mgr->vms[0], err, sizeof(err)) < 0);
    free(mgr->vms[0].ram);
    mgr->vms[0].ram = NULL;
    mgr->elf = NULL;
    free_mgr(mgr);
}

int main(void)
{
    test_elf_validation();
    test_load_elf_image();
    test_read_file();
    test_set_error();
    test_clocks();
    test_events();
    test_run_state_helpers();
    test_device_reset_and_log();
    test_process_events();
    test_submit_tx_and_wait();
    test_port_reads();
    test_port_writes();
    test_global_mmio();
    test_public_api_guards();
    test_step_vm_with_fake_run();
    test_execute_loop_guards();
    test_create_fault_injection();
    if (failures != 0) {
        (void)fprintf(stderr, "%d manager unit checks failed\n", failures);
        return 1;
    }
    (void)printf("manager unit tests passed\n");
    return 0;
}
