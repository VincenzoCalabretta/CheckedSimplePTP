#ifndef SAFE_PTP_MANAGER_MANAGER_H
#define SAFE_PTP_MANAGER_MANAGER_H

#include <stddef.h>
#include <stdint.h>

#define MGR_NODE_COUNT 3u
#define MGR_LINK_COUNT 3u
#define MGR_PORT_COUNT 2u

struct mgr;

/* Create three VMs from the ELF image. Virtual time starts at zero. */
int mgr_create(const char *elf_path, struct mgr **out, char *err, size_t err_size);
void mgr_destroy(struct mgr *mgr);

uint64_t mgr_now(const struct mgr *mgr);

/*
 * Run deterministic virtual time until time_ns. Returns 0 at a quiescent
 * boundary at or after time_ns, -1 on error.
 */
int mgr_run_until(struct mgr *mgr, uint64_t time_ns, char *err, size_t err_size);

/* Request stopped guests to transfer coverage and shut down cleanly. */
int mgr_stop(struct mgr *mgr, char *err, size_t err_size);

/* Fault injection. Node failures are cold restarts on recovery. */
void mgr_set_link_down(struct mgr *mgr, unsigned link, int down);
int mgr_fail_node(struct mgr *mgr, unsigned node);
int mgr_recover_node(struct mgr *mgr, unsigned node, char *err, size_t err_size);

/* True local clock of a running node at the current virtual time. */
int mgr_node_time(const struct mgr *mgr, unsigned node, uint64_t *local_ns);

/* Total frames placed on the wire for a physical link (both directions). */
uint64_t mgr_link_frames(const struct mgr *mgr, unsigned link);

/* Coverage bytes transferred by a guest on shutdown. */
const uint8_t *mgr_guest_coverage(const struct mgr *mgr, unsigned node, size_t *len);

/* Guest debug log. */
const char *mgr_guest_log(const struct mgr *mgr, unsigned node);

#endif
