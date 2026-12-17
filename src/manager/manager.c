#define _GNU_SOURCE
#include "manager_internal.h"

#include "../platform/boot.h"

#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <linux/kvm.h>
#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

struct endpoint {
    uint8_t node;
    uint8_t port;
};

static const struct endpoint link_ends[MGR_LINK_COUNT][2] = {
    { { 0, 0 }, { 1, 1 } }, /* link 0: A.p0 - B.p1 */
    { { 1, 0 }, { 2, 1 } }, /* link 1: B.p0 - C.p1 */
    { { 2, 0 }, { 0, 1 } }, /* link 2: C.p0 - A.p1 (passive) */
};

struct port_route {
    uint8_t link;
    uint8_t dir;
    uint8_t peer_node;
    uint8_t peer_port;
};

static const struct port_route port_routes[MGR_NODE_COUNT][MGR_PORT_COUNT] = {
    { { 0, 0, 1, 1 }, { 2, 1, 2, 0 } },
    { { 1, 0, 2, 1 }, { 0, 1, 0, 0 } },
    { { 2, 0, 0, 1 }, { 1, 1, 1, 0 } },
};

static const uint8_t node_priority[MGR_NODE_COUNT] = { 10, 20, 30 };
static const uint64_t node_enabled_mask[MGR_NODE_COUNT] = { 1, 3, 2 };
static const int64_t node_initial_offset[MGR_NODE_COUNT] = { 0, 500000, 900000 };
static const int64_t node_drift[MGR_NODE_COUNT] = { 0, 100000, -80000 };
static const uint16_t node_port_numbers[MGR_NODE_COUNT][MGR_PORT_COUNT] = {
    { 1, 2 }, { 1, 2 }, { 1, 2 }
};
static const uint8_t node_clock_ids[MGR_NODE_COUNT][8] = {
    { 0x02, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00, 0x01 },
    { 0x02, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00, 0x02 },
    { 0x02, 0x00, 0x00, 0xff, 0xfe, 0x00, 0x00, 0x03 },
};
static const uint8_t node_macs[MGR_NODE_COUNT][MGR_PORT_COUNT][6] = {
    { { 0x02, 0x00, 0x00, 0x00, 0x00, 0x0a }, { 0x02, 0x00, 0x00, 0x00, 0x00, 0x0b } },
    { { 0x02, 0x00, 0x00, 0x00, 0x00, 0x14 }, { 0x02, 0x00, 0x00, 0x00, 0x00, 0x15 } },
    { { 0x02, 0x00, 0x00, 0x00, 0x00, 0x1e }, { 0x02, 0x00, 0x00, 0x00, 0x00, 0x1f } },
};

static int fault_after = -1;
static struct kvm_run *fake_kvm_run;

void mgr_test_set_fail_after(int successful_calls)
{
    fault_after = successful_calls;
}

void mgr_test_set_fake_kvm_run(struct kvm_run *run)
{
    fake_kvm_run = run;
}

static int injected_failure(void)
{
    if (fault_after < 0) {
        return 0;
    }
    if (fault_after == 0) {
        fault_after = -1;
        return 1;
    }
    fault_after--;
    return 0;
}

void *mgr_malloc(size_t size)
{
    if (injected_failure() != 0) {
        return NULL;
    }
    return malloc(size);
}

void *mgr_calloc(size_t count, size_t size)
{
    if (injected_failure() != 0) {
        return NULL;
    }
    return calloc(count, size);
}

int mgr_open(const char *path, int flags)
{
    if (injected_failure() != 0) {
        errno = EIO;
        return -1;
    }
    return open(path, flags);
}

int mgr_fstat(int fd, void *st)
{
    if (injected_failure() != 0) {
        errno = EIO;
        return -1;
    }
    return fstat(fd, st);
}

ssize_t mgr_read(int fd, void *buf, size_t count)
{
    if (injected_failure() != 0) {
        errno = EINTR;
        return -1;
    }
    return read(fd, buf, count);
}

int mgr_ioctl(int fd, unsigned long request, void *arg)
{
    if (fake_kvm_run != NULL) {
        if (request == KVM_RUN) {
            return 0;
        }
    }
    if (injected_failure() != 0) {
        errno = EIO;
        return -1;
    }
    return ioctl(fd, request, arg);
}

void *mgr_mmap(size_t length, int prot, int flags, int fd)
{
    if (injected_failure() != 0) {
        errno = EIO;
        return MAP_FAILED;
    }
    return mmap(NULL, length, prot, flags, fd, 0);
}

void set_error(char *err, size_t cap, const char *fmt, ...)
{
    va_list ap;

    if (cap == 0u) {
        return;
    }
    va_start(ap, fmt);
    (void)vsnprintf(err, cap, fmt, ap);
    va_end(ap);
}

static void put_u64(uint8_t *base, uint64_t offset, uint64_t value)
{
    memcpy(base + offset, &value, sizeof(value));
}

static void build_page_tables(uint8_t *ram)
{
    const uint64_t pml4 = PAGE_TABLE_GPA;
    const uint64_t pdpt = pml4 + 0x1000ULL;
    const uint64_t pd = pdpt + 0x1000ULL;

    put_u64(ram, pml4, pdpt | 0x3ULL);
    for (uint64_t i = 0; i < 4u; i++) {
        put_u64(ram, pdpt + i * 8u, (pd + i * 0x1000ULL) | 0x3ULL);
        for (uint64_t j = 0; j < 512u; j++) {
            uint64_t gpa = (i * 512u + j) * 0x200000ULL;
            put_u64(ram, pd + i * 0x1000ULL + j * 8u, gpa | 0x83ULL);
        }
    }
}

int valid_elf_header(const Elf64_Ehdr *eh)
{
    if (memcmp(eh->e_ident, ELFMAG, SELFMAG) != 0) {
        return 0;
    }
    if (eh->e_ident[EI_CLASS] != ELFCLASS64) {
        return 0;
    }
    if (eh->e_ident[EI_DATA] != ELFDATA2LSB) {
        return 0;
    }
    if (eh->e_type != ET_EXEC) {
        return 0;
    }
    if (eh->e_machine != EM_X86_64) {
        return 0;
    }
    return eh->e_phentsize >= sizeof(Elf64_Phdr);
}

int valid_program_headers(const Elf64_Ehdr *eh, size_t image_size)
{
    if (eh->e_phnum == 0u) {
        return 0;
    }
    if (eh->e_phoff > image_size) {
        return 0;
    }
    return (uint64_t)eh->e_phnum * (uint64_t)eh->e_phentsize <= image_size - eh->e_phoff;
}

int valid_elf_segment(const Elf64_Phdr *seg, size_t image_size)
{
    if (seg->p_filesz > seg->p_memsz) {
        return 0;
    }
    if (seg->p_offset > image_size) {
        return 0;
    }
    if (seg->p_filesz > image_size - seg->p_offset) {
        return 0;
    }
    if (seg->p_paddr > MGR_RAM_SIZE) {
        return 0;
    }
    return seg->p_memsz <= (uint64_t)MGR_RAM_SIZE - seg->p_paddr;
}

int load_elf_image(uint8_t *ram, const uint8_t *image, size_t image_size,
                          uint64_t *entry, char *err, size_t err_size)
{
    if (image_size < sizeof(Elf64_Ehdr)) {
        set_error(err, err_size, "guest image too small");
        return -1;
    }
    const Elf64_Ehdr *eh = (const Elf64_Ehdr *)image;
    if (!valid_elf_header(eh)) {
        set_error(err, err_size, "guest image is not an x86_64 ELF64 executable");
        return -1;
    }
    if (!valid_program_headers(eh, image_size)) {
        set_error(err, err_size, "guest ELF has invalid program header table");
        return -1;
    }
    const Elf64_Phdr *ph = (const Elf64_Phdr *)(image + eh->e_phoff);
    for (uint16_t i = 0; i < eh->e_phnum; i++) {
        const Elf64_Phdr *seg = &ph[i];
        if (seg->p_type != PT_LOAD) {
            continue;
        }
        if (seg->p_memsz == 0u) {
            continue;
        }
        if (!valid_elf_segment(seg, image_size)) {
            set_error(err, err_size, "guest ELF segment does not fit guest RAM");
            return -1;
        }
        memcpy(ram + seg->p_paddr, image + seg->p_offset, (size_t)seg->p_filesz);
        if (seg->p_memsz > seg->p_filesz) {
            memset(ram + seg->p_paddr + seg->p_filesz, 0,
                   (size_t)(seg->p_memsz - seg->p_filesz));
        }
    }
    *entry = eh->e_entry;
    return 0;
}

int read_file(const char *path, uint8_t **data, size_t *size, char *err,
                     size_t err_size)
{
    int fd = mgr_open(path, O_RDONLY | O_CLOEXEC);
    struct stat st;
    uint8_t *buf;
    size_t done = 0;

    if (fd < 0) {
        set_error(err, err_size, "open %s: %s", path, strerror(errno));
        return -1;
    }
    if (mgr_fstat(fd, &st) != 0) {
        set_error(err, err_size, "stat %s failed", path);
        (void)close(fd);
        return -1;
    }
    if (st.st_size <= 0 || (uint64_t)st.st_size > (16ULL << 20)) {
        set_error(err, err_size, "invalid guest ELF size");
        (void)close(fd);
        return -1;
    }
    buf = mgr_malloc((size_t)st.st_size);
    if (buf == NULL) {
        set_error(err, err_size, "out of memory");
        (void)close(fd);
        return -1;
    }
    while (done < (size_t)st.st_size) {
        ssize_t n = mgr_read(fd, buf + done, (size_t)st.st_size - done);
        if (n < 0 && errno == EINTR) {
            continue;
        }
        if (n <= 0) {
            set_error(err, err_size, "read %s failed", path);
            free(buf);
            (void)close(fd);
            return -1;
        }
        done += (size_t)n;
    }
    (void)close(fd);
    *data = buf;
    *size = done;
    return 0;
}

int64_t clock_offset_at(const struct sim_clock *clock, uint64_t now)
{
    if (clock->frozen != 0) {
        return 0;
    }
    int64_t rate = clock->drift_ppb + clock->adj_ppb;
    __int128 elapsed = (__int128)(now - clock->ref_ns) * (__int128)rate;
    return clock->offset_ns + (int64_t)(elapsed / 1000000000);
}

int64_t clock_local_at(const struct sim_clock *clock, uint64_t now)
{
    if (clock->frozen != 0) {
        return clock->frozen_local_ns;
    }
    return (int64_t)now + clock_offset_at(clock, now);
}

void clock_settle(struct sim_clock *clock, uint64_t now)
{
    if (clock->frozen != 0) {
        return;
    }
    clock->offset_ns = clock_offset_at(clock, now);
    clock->ref_ns = now;
}

void clock_step(struct sim_clock *clock, int64_t delta_ns, uint64_t now)
{
    clock_settle(clock, now);
    clock->offset_ns += delta_ns;
}

void clock_adjust_freq(struct sim_clock *clock, int32_t ppb, uint64_t now)
{
    clock_settle(clock, now);
    clock->adj_ppb = ppb;
}

void clock_init(struct sim_clock *clock, unsigned node, uint64_t now)
{
    memset(clock, 0, sizeof(*clock));
    clock->drift_ppb = node_drift[node];
    clock->initial_offset_ns = node_initial_offset[node];
    clock->offset_ns = clock->initial_offset_ns;
    clock->ref_ns = now;
}

void port_reset(struct mgr_port *port)
{
    memset(port, 0, sizeof(*port));
}

void vm_reset_device_state(struct mgr_vm *vm)
{
    for (unsigned p = 0; p < MGR_PORT_COUNT; p++) {
        port_reset(&vm->ports[p]);
    }
    vm->log_len = 0;
    vm->log[0] = '\0';
    vm->cov_received = 0;
    vm->cov_len = 0;
    vm->cov_done = 0;
    vm->step_lo = 0;
    vm->wait_lo = 0;
    vm->blocked = 0;
    vm->wait_gen++;
}

static struct kvm_segment data_segment(void)
{
    struct kvm_segment seg;

    memset(&seg, 0, sizeof(seg));
    seg.selector = 0x10;
    seg.limit = 0xffffffffu;
    seg.type = 3;
    seg.present = 1;
    seg.db = 1;
    seg.s = 1;
    seg.g = 1;
    return seg;
}

static int install_cpuid(struct mgr *mgr, struct mgr_vm *vm, char *err, size_t err_size)
{
    struct kvm_cpuid2 *cpuid;
    size_t size = sizeof(*cpuid) + 100u * sizeof(cpuid->entries[0]);
    int rc = -1;

    cpuid = mgr_calloc(1, size);
    if (cpuid == NULL) {
        set_error(err, err_size, "out of memory for CPUID");
        return -1;
    }
    cpuid->nent = 100;
    if (mgr_ioctl(mgr->kvm_fd, KVM_GET_SUPPORTED_CPUID, cpuid) != 0) {
        set_error(err, err_size, "KVM_GET_SUPPORTED_CPUID: %s", strerror(errno));
    } else if (mgr_ioctl(vm->vcpu_fd, KVM_SET_CPUID2, cpuid) != 0) {
        set_error(err, err_size, "KVM_SET_CPUID2: %s", strerror(errno));
    } else {
        rc = 0;
    }
    free(cpuid);
    return rc;
}

static int create_vm(struct mgr *mgr, struct mgr_vm *vm, char *err, size_t err_size)
{
    struct kvm_userspace_memory_region region;
    uint32_t ram_size = MGR_RAM_SIZE;

    vm->vm_fd = mgr_ioctl(mgr->kvm_fd, KVM_CREATE_VM, NULL);
    if (vm->vm_fd < 0) {
        set_error(err, err_size, "KVM_CREATE_VM: %s", strerror(errno));
        return -1;
    }
    vm->ram = mgr_mmap(ram_size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1);
    if (vm->ram == MAP_FAILED) {
        set_error(err, err_size, "guest RAM mmap: %s", strerror(errno));
        return -1;
    }
    memset(&region, 0, sizeof(region));
    region.slot = 0;
    region.guest_phys_addr = 0;
    region.memory_size = ram_size;
    region.userspace_addr = (uintptr_t)vm->ram;
    if (mgr_ioctl(vm->vm_fd, KVM_SET_USER_MEMORY_REGION, &region) != 0) {
        set_error(err, err_size, "KVM_SET_USER_MEMORY_REGION: %s", strerror(errno));
        return -1;
    }
    vm->vcpu_fd = mgr_ioctl(vm->vm_fd, KVM_CREATE_VCPU, NULL);
    if (vm->vcpu_fd < 0) {
        set_error(err, err_size, "KVM_CREATE_VCPU: %s", strerror(errno));
        return -1;
    }
    vm->run_size = mgr_ioctl(mgr->kvm_fd, KVM_GET_VCPU_MMAP_SIZE, NULL);
    if (vm->run_size < (int)sizeof(struct kvm_run)) {
        set_error(err, err_size, "KVM_GET_VCPU_MMAP_SIZE failed");
        return -1;
    }
    vm->run = mgr_mmap((size_t)vm->run_size, PROT_READ | PROT_WRITE, MAP_SHARED, vm->vcpu_fd);
    if (vm->run == MAP_FAILED) {
        set_error(err, err_size, "kvm_run mmap: %s", strerror(errno));
        return -1;
    }
    if (install_cpuid(mgr, vm, err, err_size) != 0) {
        return -1;
    }
    return 0;
}

int boot_vm(struct mgr *mgr, struct mgr_vm *vm, char *err, size_t err_size)
{
    struct kvm_sregs sregs;
    struct kvm_regs regs;
    struct ptp_boot_info info;
    uint64_t stack_top = ((uint64_t)MGR_RAM_SIZE - 0x1000ULL) & ~0xfULL;

    memset(vm->ram, 0, MGR_RAM_SIZE);
    if (load_elf_image(vm->ram, mgr->elf, mgr->elf_size, &vm->entry, err, err_size) != 0) {
        return -1;
    }
    vm_reset_device_state(vm);
    build_page_tables(vm->ram);
    memset(&info, 0, sizeof(info));
    info.magic = PTP_BOOT_MAGIC;
    info.dev_base = PTP_DEV_BASE;
    info.node_id = vm->id;
    info.ram_size = MGR_RAM_SIZE;
    info.priority = node_priority[vm->id];
    info.enabled_mask = node_enabled_mask[vm->id];
    info.port_number[0] = node_port_numbers[vm->id][0];
    info.port_number[1] = node_port_numbers[vm->id][1];
    memcpy(info.clock_id, node_clock_ids[vm->id], 8);
    memcpy(info.mac, node_macs[vm->id], sizeof(info.mac));
    memcpy(vm->ram + BOOT_INFO_GPA, &info, sizeof(info));
    put_u64(vm->ram, stack_top - 8u, 0u);

    if (mgr_ioctl(vm->vcpu_fd, KVM_GET_SREGS, &sregs) != 0) {
        set_error(err, err_size, "KVM_GET_SREGS: %s", strerror(errno));
        return -1;
    }
    sregs.cr0 = 0x80050033ULL;
    sregs.cr4 = 0x20ULL;
    sregs.efer = 0x500ULL;
    sregs.cr3 = PAGE_TABLE_GPA;
    sregs.cs = (struct kvm_segment){
        .selector = 0x8,
        .limit = 0xffffffffu,
        .type = 11,
        .present = 1,
        .s = 1,
        .l = 1,
        .g = 1,
    };
    sregs.ds = data_segment();
    sregs.es = data_segment();
    sregs.ss = data_segment();
    sregs.fs = data_segment();
    sregs.gs = data_segment();
    if (mgr_ioctl(vm->vcpu_fd, KVM_SET_SREGS, &sregs) != 0) {
        set_error(err, err_size, "KVM_SET_SREGS: %s", strerror(errno));
        return -1;
    }
    memset(&regs, 0, sizeof(regs));
    regs.rip = vm->entry;
    regs.rsp = stack_top - 8u;
    regs.rflags = 0x2ULL;
    regs.rdi = BOOT_INFO_GPA;
    if (mgr_ioctl(vm->vcpu_fd, KVM_SET_REGS, &regs) != 0) {
        set_error(err, err_size, "KVM_SET_REGS: %s", strerror(errno));
        return -1;
    }
    return 0;
}

/* ---- Event heap: ordered by (time, sequence) ---- */

int event_less(const struct mgr_event *a, const struct mgr_event *b)
{
    if (a->time != b->time) {
        return a->time < b->time;
    }
    return a->seq < b->seq;
}

int event_push(struct mgr *mgr, const struct mgr_event *event)
{
    struct mgr_event ev = *event;

    if (mgr->event_count >= MGR_EVENT_CAPACITY) {
        mgr->fatal = 1;
        return -1;
    }
    ev.seq = mgr->event_seq++;
    size_t i = mgr->event_count++;
    mgr->events[i] = ev;
    while (i > 0u) {
        size_t parent = (i - 1u) / 2u;
        if (!event_less(&mgr->events[i], &mgr->events[parent])) {
            break;
        }
        struct mgr_event tmp = mgr->events[i];
        mgr->events[i] = mgr->events[parent];
        mgr->events[parent] = tmp;
        i = parent;
    }
    return 0;
}

struct mgr_event event_pop(struct mgr *mgr)
{
    struct mgr_event top = mgr->events[0];

    mgr->event_count--;
    mgr->events[0] = mgr->events[mgr->event_count];
    size_t i = 0;
    for (;;) {
        size_t left = i * 2u + 1u;
        size_t right = left + 1u;
        size_t best = i;
        if (left < mgr->event_count &&
            event_less(&mgr->events[left], &mgr->events[best])) {
            best = left;
        }
        if (right < mgr->event_count &&
            event_less(&mgr->events[right], &mgr->events[best])) {
            best = right;
        }
        if (best == i) {
            break;
        }
        struct mgr_event tmp = mgr->events[i];
        mgr->events[i] = mgr->events[best];
        mgr->events[best] = tmp;
        i = best;
    }
    return top;
}

void vm_wake(struct mgr_vm *vm)
{
    if (vm->blocked != 0) {
        vm->blocked = 0;
        vm->wait_gen++;
    }
}

int any_runnable(const struct mgr *mgr)
{
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        const struct mgr_vm *vm = &mgr->vms[i];
        if (vm->down == 0 && vm->blocked == 0 && vm->done == 0) {
            return 1;
        }
    }
    return 0;
}

int all_active_done(const struct mgr *mgr)
{
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        const struct mgr_vm *vm = &mgr->vms[i];
        if (vm->down == 0 && vm->done == 0) {
            return 0;
        }
    }
    return 1;
}

void event_push_rx(struct mgr *mgr, const struct mgr_event *tx_event)
{
    struct mgr_event rx;
    const struct endpoint *dst = &link_ends[tx_event->link][tx_event->dir ^ 1u];

    memset(&rx, 0, sizeof(rx));
    rx.time = mgr->now + MGR_PROPAGATION_NS;
    rx.type = EV_RX;
    rx.node = dst->node;
    rx.port = dst->port;
    rx.link = tx_event->link;
    rx.len = tx_event->len;
    rx.gen = mgr->vms[dst->node].gen;
    memcpy(rx.frame, tx_event->frame, tx_event->len);
    (void)event_push(mgr, &rx);
}

void process_event(struct mgr *mgr, const struct mgr_event *event)
{
    struct mgr_vm *vm;

    if (event->type == EV_WAIT_TIMER) {
        vm = &mgr->vms[event->node];
        if (vm->blocked != 0 && vm->wait_gen == event->gen) {
            vm->blocked = 0;
        }
        return;
    }
    if (event->type == EV_TX_START) {
        vm = &mgr->vms[event->node];
        if (vm->down != 0 || vm->gen != event->gen) {
            return;
        }
        struct mgr_port *port = &vm->ports[event->port];
        int64_t ts = clock_local_at(&vm->clock, mgr->now);
        if (port->done_count == MGR_DONE_DEPTH) {
            mgr->fatal = 1;
            return;
        }
        unsigned tail = (port->done_head + port->done_count) % MGR_DONE_DEPTH;
        port->done[tail].tag = event->tag;
        port->done[tail].ts_ns = ts;
        port->done_count++;
        vm_wake(vm);
        if (mgr->link_down[event->link] != 0) {
            return;
        }
        mgr->link_frames[event->link]++;
        event_push_rx(mgr, event);
        return;
    }
    /* EV_RX */
    if (mgr->link_down[event->link] != 0) {
        return;
    }
    vm = &mgr->vms[event->node];
    if (vm->down != 0 || vm->gen != event->gen) {
        return;
    }
    struct mgr_port *port = &vm->ports[event->port];
    if (port->rx_count == MGR_RX_DEPTH) {
        return;
    }
    unsigned tail = (port->rx_head + port->rx_count) % MGR_RX_DEPTH;
    struct rx_slot *slot = &port->rx[tail];
    slot->len = event->len;
    slot->read_pos = 0;
    slot->ts_ns = clock_local_at(&vm->clock, mgr->now);
    memcpy(slot->data, event->frame, event->len);
    port->rx_count++;
    vm_wake(vm);
}

void submit_tx(struct mgr *mgr, struct mgr_vm *vm, unsigned port_index,
                      const uint8_t *frame, size_t len, uint64_t tag)
{
    const struct port_route *route = &port_routes[vm->id][port_index];
    uint64_t start = mgr->now;

    if (mgr->link_free[route->link][route->dir] > start) {
        start = mgr->link_free[route->link][route->dir];
    }
    mgr->link_free[route->link][route->dir] = start + MGR_SERIALIZATION_NS;
    struct mgr_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.time = start;
    ev.type = EV_TX_START;
    ev.node = (uint8_t)vm->id;
    ev.port = (uint8_t)port_index;
    ev.link = route->link;
    ev.dir = route->dir;
    ev.gen = vm->gen;
    ev.tag = tag;
    ev.len = (uint16_t)len;
    memcpy(ev.frame, frame, len);
    (void)event_push(mgr, &ev);
}

void set_wait(struct mgr *mgr, struct mgr_vm *vm, uint64_t deadline_local)
{
    int64_t local_now = clock_local_at(&vm->clock, mgr->now);

    if (deadline_local <= (uint64_t)local_now) {
        return;
    }
    uint64_t delta = deadline_local - (uint64_t)local_now;
    if (delta > (1ULL << 40)) {
        delta = 1ULL << 40;
    }
    int64_t rate = vm->clock.drift_ppb + vm->clock.adj_ppb;
    __int128 numerator = (__int128)delta * 1000000000;
    __int128 denominator = (__int128)1000000000 + rate;
    uint64_t wake_delta = (uint64_t)((numerator + denominator - 1) / denominator);
    vm->blocked = 1;
    vm->wait_gen++;
    struct mgr_event ev;
    memset(&ev, 0, sizeof(ev));
    ev.time = mgr->now + wake_delta;
    ev.type = EV_WAIT_TIMER;
    ev.node = (uint8_t)vm->id;
    ev.gen = vm->wait_gen;
    (void)event_push(mgr, &ev);
}

void log_byte(struct mgr_vm *vm, uint8_t c)
{
    if (vm->log_len + 1u < sizeof(vm->log)) {
        vm->log[vm->log_len++] = (char)c;
        vm->log[vm->log_len] = '\0';
    }
}

void finish_tx_frame(struct mgr *mgr, struct mgr_vm *vm, unsigned port_index,
                            const uint8_t *frame, size_t len, uint64_t tag)
{
    submit_tx(mgr, vm, port_index, frame, len, tag);
}

int handle_port_read(struct mgr_vm *vm, unsigned port_index, uint32_t reg,
                            uint64_t *value, char *err, size_t err_size)
{
    struct mgr_port *port = &vm->ports[port_index];

    switch (reg) {
    case PTP_PREG_TX_DONE_COUNT:
        *value = port->done_count;
        return 0;
    case PTP_PREG_TX_DONE_TAG_LO:
        *value = port->done_count > 0u ? (uint32_t)port->done[port->done_head].tag : 0u;
        return 0;
    case PTP_PREG_TX_DONE_TAG_HI:
        *value = port->done_count > 0u
                     ? (uint32_t)(port->done[port->done_head].tag >> 32)
                     : 0u;
        return 0;
    case PTP_PREG_TX_DONE_TS_LO:
        *value = port->done_count > 0u
                     ? (uint32_t)(uint64_t)port->done[port->done_head].ts_ns
                     : 0u;
        return 0;
    case PTP_PREG_TX_DONE_TS_HI:
        *value = port->done_count > 0u
                     ? (uint32_t)((uint64_t)port->done[port->done_head].ts_ns >> 32)
                     : 0u;
        return 0;
    case PTP_PREG_RX_AVAILABLE:
        *value = port->rx_count > 0u ? 1u : 0u;
        return 0;
    case PTP_PREG_RX_TS_LO:
        *value = port->rx_count > 0u
                     ? (uint32_t)(uint64_t)port->rx[port->rx_head].ts_ns
                     : 0u;
        return 0;
    case PTP_PREG_RX_TS_HI:
        *value = port->rx_count > 0u
                     ? (uint32_t)((uint64_t)port->rx[port->rx_head].ts_ns >> 32)
                     : 0u;
        return 0;
    case PTP_PREG_RX_LEN:
        *value = port->rx_count > 0u ? port->rx[port->rx_head].len : 0u;
        return 0;
    case PTP_PREG_RX_DATA: {
        uint32_t word = 0;
        if (port->rx_count == 0u) {
            *value = 0;
            return 0;
        }
        struct rx_slot *slot = &port->rx[port->rx_head];
        for (unsigned i = 0; i < 4u; i++) {
            unsigned pos = (unsigned)slot->read_pos + i;
            if (pos < slot->len) {
                word |= (uint32_t)slot->data[pos] << (i * 8u);
            }
        }
        slot->read_pos = (uint16_t)(slot->read_pos + 4u);
        if (slot->read_pos >= slot->len) {
            port->rx_head = (port->rx_head + 1u) % MGR_RX_DEPTH;
            port->rx_count--;
        }
        *value = word;
        return 0;
    }
    default:
        set_error(err, err_size, "unknown port read 0x%x", reg);
        return -1;
    }
}

int handle_port_write(struct mgr *mgr, struct mgr_vm *vm, unsigned port_index,
                             uint32_t reg, uint32_t value, char *err, size_t err_size)
{
    struct mgr_port *port = &vm->ports[port_index];

    switch (reg) {
    case PTP_PREG_TX_BEGIN:
        if (value == 0u || value > MGR_MAX_FRAME) {
            port->tx_active = 0;
            return 0;
        }
        port->tx_active = 1;
        port->tx_expected = value;
        port->tx_len = 0;
        return 0;
    case PTP_PREG_TX_TAG_LO:
        port->tx_tag = (port->tx_tag & 0xffffffff00000000ULL) | value;
        return 0;
    case PTP_PREG_TX_TAG_HI:
        port->tx_tag = (port->tx_tag & 0xffffffffULL) | ((uint64_t)value << 32);
        return 0;
    case PTP_PREG_TX_DATA: {
        if (port->tx_active == 0) {
            return 0;
        }
        for (unsigned i = 0; i < 4u; i++) {
            if (port->tx_len < port->tx_expected) {
                port->tx_stage[port->tx_len++] = (uint8_t)(value >> (i * 8u));
            }
        }
        if (port->tx_len == port->tx_expected) {
            port->tx_active = 0;
            finish_tx_frame(mgr, vm, port_index, port->tx_stage, port->tx_len, port->tx_tag);
        }
        return 0;
    }
    case PTP_PREG_TX_DONE_POP:
        if (port->done_count > 0u) {
            port->done_head = (port->done_head + 1u) % MGR_DONE_DEPTH;
            port->done_count--;
        }
        return 0;
    default:
        set_error(err, err_size, "unknown port write 0x%x", reg);
        return -1;
    }
}

int handle_mmio(struct mgr *mgr, struct mgr_vm *vm, uint64_t offset, int is_write,
                       uint64_t value, uint64_t *read_value, char *err, size_t err_size)
{
    *read_value = 0;
    if (offset >= PTP_PORT_REGION_BASE && offset < PTP_DEV_WINDOW_SIZE) {
        unsigned port_index = (unsigned)((offset - PTP_PORT_REGION_BASE) /
                                         PTP_PORT_REGION_SIZE);
        if (port_index >= MGR_PORT_COUNT) {
            set_error(err, err_size, "bad port MMIO 0x%llx", (unsigned long long)offset);
            return -1;
        }
        uint32_t reg = (uint32_t)((offset - PTP_PORT_REGION_BASE) % PTP_PORT_REGION_SIZE);
        if (is_write != 0) {
            return handle_port_write(mgr, vm, port_index, reg, (uint32_t)value, err,
                                     err_size);
        }
        return handle_port_read(vm, port_index, reg, read_value, err, err_size);
    }

    if (is_write != 0) {
        switch (offset) {
        case PTP_REG_LOG:
            log_byte(vm, (uint8_t)value);
            return 0;
        case PTP_REG_SHUTDOWN:
            vm->done = 1;
            vm->blocked = 0;
            return 0;
        case PTP_REG_WAIT_LO:
            vm->wait_lo = (uint32_t)value;
            return 0;
        case PTP_REG_WAIT_HI:
            set_wait(mgr, vm,
                     ((uint64_t)(uint32_t)value << 32) | (uint64_t)vm->wait_lo);
            return 0;
        case PTP_REG_COV_DATA:
            if (vm->cov_received + 4u <= MGR_COV_CAPACITY) {
                for (unsigned i = 0; i < 4u; i++) {
                    vm->cov[vm->cov_received++] = (uint8_t)(value >> (i * 8u));
                }
            }
            return 0;
        case PTP_REG_COV_DONE:
            if (value <= vm->cov_received) {
                vm->cov_len = (size_t)value;
                vm->cov_done = 1;
            }
            return 0;
        case PTP_REG_STEP_LO:
            vm->step_lo = (uint32_t)value;
            return 0;
        case PTP_REG_STEP_HI:
            clock_step(&vm->clock,
                       (int64_t)(((uint64_t)(uint32_t)value << 32) |
                                 (uint64_t)vm->step_lo),
                       mgr->now);
            return 0;
        case PTP_REG_FREQ_ADJ:
            clock_adjust_freq(&vm->clock, (int32_t)(uint32_t)value, mgr->now);
            return 0;
        default:
            set_error(err, err_size, "unknown MMIO write 0x%llx",
                      (unsigned long long)offset);
            return -1;
        }
    }

    switch (offset) {
    case PTP_REG_TIME_LO:
        *read_value = (uint32_t)(uint64_t)clock_local_at(&vm->clock, mgr->now);
        return 0;
    case PTP_REG_TIME_HI:
        *read_value = (uint32_t)((uint64_t)clock_local_at(&vm->clock, mgr->now) >> 32);
        return 0;
    case PTP_REG_COV_SIZE:
        *read_value = MGR_COV_CAPACITY;
        return 0;
    case PTP_REG_CTRL:
        *read_value = mgr->stopping != 0 ? 1u : 0u;
        return 0;
    default:
        set_error(err, err_size, "unknown MMIO read 0x%llx", (unsigned long long)offset);
        return -1;
    }
}

int step_vm(struct mgr *mgr, struct mgr_vm *vm, char *err, size_t err_size)
{
    if (mgr_ioctl(vm->vcpu_fd, KVM_RUN, NULL) != 0) {
        set_error(err, err_size, "node %u KVM_RUN: %s", vm->id, strerror(errno));
        return -1;
    }
    if (vm->run->exit_reason != KVM_EXIT_MMIO) {
        set_error(err, err_size, "node %u unexpected KVM exit %u (log: %s)", vm->id,
                  vm->run->exit_reason, vm->log);
        return -1;
    }
    struct kvm_run *run = vm->run;
    if (run->mmio.len != 4u) {
        set_error(err, err_size, "node %u MMIO width %u unsupported", vm->id,
                  run->mmio.len);
        return -1;
    }
    if (run->mmio.phys_addr < PTP_DEV_BASE ||
        run->mmio.phys_addr >= PTP_DEV_BASE + PTP_DEV_WINDOW_SIZE) {
        set_error(err, err_size, "node %u MMIO outside device", vm->id);
        return -1;
    }
    uint64_t value = 0;
    memcpy(&value, run->mmio.data, 4u);
    uint64_t read_value = 0;
    if (handle_mmio(mgr, vm, run->mmio.phys_addr - PTP_DEV_BASE,
                    run->mmio.is_write != 0, value, &read_value, err, err_size) != 0) {
        return -1;
    }
    if (run->mmio.is_write == 0) {
        memset(run->mmio.data, 0, sizeof(run->mmio.data));
        memcpy(run->mmio.data, &read_value, 4u);
    }
    return 0;
}

static int next_runnable_index(const struct mgr *mgr, unsigned *index)
{
    for (unsigned k = 0; k < MGR_NODE_COUNT; k++) {
        unsigned i = (mgr->rr_cursor + k) % MGR_NODE_COUNT;
        const struct mgr_vm *vm = &mgr->vms[i];
        if (vm->down == 0 && vm->blocked == 0 && vm->done == 0) {
            *index = i;
            return 1;
        }
    }
    return 0;
}

int execute_loop(struct mgr *mgr, uint64_t target, char *err, size_t err_size)
{
    for (;;) {
        unsigned index = 0;
        while (next_runnable_index(mgr, &index)) {
            mgr->rr_cursor = (index + 1u) % MGR_NODE_COUNT;
            if (step_vm(mgr, &mgr->vms[index], err, err_size) != 0) {
                return -1;
            }
        }
        while (mgr->event_count > 0u && mgr->events[0].time <= mgr->now) {
            struct mgr_event ev = event_pop(mgr);
            process_event(mgr, &ev);
            if (mgr->fatal != 0) {
                set_error(err, err_size, "manager internal limit reached");
                return -1;
            }
        }
        if (any_runnable(mgr)) {
            continue;
        }
        if (mgr->stopping != 0) {
            if (all_active_done(mgr)) {
                return 0;
            }
            if (mgr->event_count == 0u) {
                set_error(err, err_size, "guests blocked while stopping (log: %s)",
                          mgr->vms[0].log);
                return -1;
            }
            /* Due events were processed above, so the next event is future. */
            mgr->now = mgr->events[0].time;
            continue;
        }
        if (mgr->now >= target) {
            return 0;
        }
        uint64_t next = target;
        if (mgr->event_count > 0u && mgr->events[0].time < next) {
            next = mgr->events[0].time;
        }
        /* Either the target or a future event: both are after now. */
        mgr->now = next;
    }
}

static void destroy_vm(struct mgr_vm *vm)
{
    if (vm->run != NULL && vm->run != MAP_FAILED) {
        (void)munmap(vm->run, (size_t)vm->run_size);
        vm->run = NULL;
    }
    if (vm->ram != NULL && vm->ram != MAP_FAILED) {
        (void)munmap(vm->ram, MGR_RAM_SIZE);
        vm->ram = NULL;
    }
    if (vm->vcpu_fd >= 0) {
        (void)close(vm->vcpu_fd);
        vm->vcpu_fd = -1;
    }
    if (vm->vm_fd >= 0) {
        (void)close(vm->vm_fd);
        vm->vm_fd = -1;
    }
}

int mgr_create(const char *elf_path, struct mgr **out, char *err, size_t err_size)
{
    struct mgr *mgr;
    uint64_t entry = 0;

    *out = NULL;
    mgr = mgr_calloc(1, sizeof(*mgr));
    if (mgr == NULL) {
        set_error(err, err_size, "out of memory");
        return -1;
    }
    mgr->kvm_fd = -1;
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        mgr->vms[i].vm_fd = -1;
        mgr->vms[i].vcpu_fd = -1;
        mgr->vms[i].id = i;
        mgr->vms[i].mgr = mgr;
    }
    mgr->events = mgr_calloc(MGR_EVENT_CAPACITY, sizeof(mgr->events[0]));
    if (mgr->events == NULL) {
        set_error(err, err_size, "out of memory for event queue");
        goto fail;
    }
    mgr->kvm_fd = mgr_open("/dev/kvm", O_RDWR | O_CLOEXEC);
    if (mgr->kvm_fd < 0) {
        set_error(err, err_size, "open /dev/kvm: %s", strerror(errno));
        goto fail;
    }
    if (mgr_ioctl(mgr->kvm_fd, KVM_GET_API_VERSION, NULL) != KVM_API_VERSION) {
        set_error(err, err_size, "unexpected KVM API version");
        goto fail;
    }
    if (read_file(elf_path, &mgr->elf, &mgr->elf_size, err, err_size) != 0) {
        goto fail;
    }
    /* Dry-run load into a temporary buffer to validate the image and get
     * the entry point before creating any vCPUs. */
    uint8_t *probe = mgr_calloc(1, MGR_RAM_SIZE);
    if (probe == NULL) {
        set_error(err, err_size, "out of memory probing ELF");
        goto fail;
    }
    int load_rc = load_elf_image(probe, mgr->elf, mgr->elf_size, &entry, err, err_size);
    free(probe);
    if (load_rc != 0) {
        goto fail;
    }
    mgr->entry = entry;
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        struct mgr_vm *vm = &mgr->vms[i];
        if (create_vm(mgr, vm, err, err_size) != 0) {
            goto fail;
        }
        clock_init(&vm->clock, i, 0);
        vm->gen = 1;
        if (boot_vm(mgr, vm, err, err_size) != 0) {
            goto fail;
        }
    }
    *out = mgr;
    return 0;
fail:
    mgr_destroy(mgr);
    return -1;
}

void mgr_destroy(struct mgr *mgr)
{
    if (mgr == NULL) {
        return;
    }
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        destroy_vm(&mgr->vms[i]);
    }
    if (mgr->kvm_fd >= 0) {
        (void)close(mgr->kvm_fd);
    }
    free(mgr->events);
    free(mgr->elf);
    free(mgr);
}

uint64_t mgr_now(const struct mgr *mgr)
{
    return mgr->now;
}

int mgr_run_until(struct mgr *mgr, uint64_t time_ns, char *err, size_t err_size)
{
    if (mgr->stopping != 0) {
        set_error(err, err_size, "manager is stopping");
        return -1;
    }
    if (time_ns < mgr->now) {
        set_error(err, err_size, "virtual time cannot move backwards");
        return -1;
    }
    return execute_loop(mgr, time_ns, err, err_size);
}

int mgr_stop(struct mgr *mgr, char *err, size_t err_size)
{
    mgr->stopping = 1;
    for (unsigned i = 0; i < MGR_NODE_COUNT; i++) {
        struct mgr_vm *vm = &mgr->vms[i];
        if (vm->down != 0) {
            continue;
        }
        if (vm->blocked != 0) {
            vm->blocked = 0;
            vm->wait_gen++;
        }
    }
    return execute_loop(mgr, mgr->now, err, err_size);
}

void mgr_set_link_down(struct mgr *mgr, unsigned link, int down)
{
    if (link < MGR_LINK_COUNT) {
        mgr->link_down[link] = down != 0 ? 1 : 0;
    }
}

int mgr_fail_node(struct mgr *mgr, unsigned node)
{
    if (node >= MGR_NODE_COUNT) {
        return -1;
    }
    struct mgr_vm *vm = &mgr->vms[node];
    if (vm->down == 0) {
        int64_t local = clock_local_at(&vm->clock, mgr->now);
        vm->clock.frozen = 1;
        vm->clock.frozen_local_ns = local;
    }
    vm->down = 1;
    vm->blocked = 0;
    vm->done = 0;
    vm->gen++;
    vm->wait_gen++;
    for (unsigned p = 0; p < MGR_PORT_COUNT; p++) {
        port_reset(&vm->ports[p]);
    }
    return 0;
}

int mgr_recover_node(struct mgr *mgr, unsigned node, char *err, size_t err_size)
{
    if (node >= MGR_NODE_COUNT) {
        set_error(err, err_size, "bad node");
        return -1;
    }
    struct mgr_vm *vm = &mgr->vms[node];
    if (vm->down == 0) {
        set_error(err, err_size, "node %u is not failed", node);
        return -1;
    }
    vm->down = 0;
    vm->done = 0;
    vm->gen++;
    clock_init(&vm->clock, node, mgr->now);
    return boot_vm(mgr, vm, err, err_size);
}

int mgr_node_time(const struct mgr *mgr, unsigned node, uint64_t *local_ns)
{
    if (node >= MGR_NODE_COUNT) {
        return -1;
    }
    int64_t local = clock_local_at(&mgr->vms[node].clock, mgr->now);
    if (local < 0) {
        return -1;
    }
    *local_ns = (uint64_t)local;
    return 0;
}

uint64_t mgr_link_frames(const struct mgr *mgr, unsigned link)
{
    if (link >= MGR_LINK_COUNT) {
        return 0;
    }
    return mgr->link_frames[link];
}

const uint8_t *mgr_guest_coverage(const struct mgr *mgr, unsigned node, size_t *len)
{
    if (node >= MGR_NODE_COUNT) {
        *len = 0;
        return NULL;
    }
    const struct mgr_vm *vm = &mgr->vms[node];
    if (vm->cov_done == 0) {
        *len = 0;
        return NULL;
    }
    *len = vm->cov_len;
    return vm->cov;
}

const char *mgr_guest_log(const struct mgr *mgr, unsigned node)
{
    if (node >= MGR_NODE_COUNT) {
        return "";
    }
    return mgr->vms[node].log;
}
