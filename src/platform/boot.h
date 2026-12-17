#ifndef SAFE_PTP_PLATFORM_BOOT_H
#define SAFE_PTP_PLATFORM_BOOT_H

#include <stdint.h>

#define PTP_BOOT_MAGIC 0x31544f4f42505450ULL /* "PTPBOOT1" little-endian */
#define PTP_DEV_BASE 0xf0000000ULL
#define PTP_DEV_WINDOW_SIZE 0x1000ULL
#define PTP_PORT_REGION_BASE 0x100u
#define PTP_PORT_REGION_SIZE 0x100u
#define PTP_PORT_COUNT_DEV 2u

/* Global device register offsets, all 32-bit accesses unless noted. */
#define PTP_REG_LOG 0x0000u        /* write: low byte is emitted as a log byte */
#define PTP_REG_SHUTDOWN 0x0004u   /* write: request clean VM shutdown */
#define PTP_REG_TIME_LO 0x0008u    /* read: low 32 bits of node local time */
#define PTP_REG_TIME_HI 0x000cu    /* read: high 32 bits of node local time */
#define PTP_REG_WAIT_LO 0x0010u    /* write: low 32 bits of absolute deadline */
#define PTP_REG_WAIT_HI 0x0014u    /* write: high 32 bits; completes wait */
#define PTP_REG_COV_SIZE 0x0018u   /* read: coverage buffer capacity */
#define PTP_REG_COV_DATA 0x001cu   /* write: coverage buffer bytes, 4 per access */
#define PTP_REG_COV_DONE 0x0020u   /* write: coverage transfer complete */
#define PTP_REG_STEP_LO 0x0024u    /* write: latch low 32 bits of clock step */
#define PTP_REG_STEP_HI 0x0028u    /* write: high 32 bits; apply signed step */
#define PTP_REG_FREQ_ADJ 0x002cu   /* write: signed frequency adjustment in ppb */
#define PTP_REG_CTRL 0x0030u       /* read: bit 0 requests guest shutdown */

/* Per-port register regions start at PTP_PORT_REGION_BASE + port * 0x100. */
#define PTP_PREG_TX_BEGIN 0x00u       /* write: frame length, starts staging */
#define PTP_PREG_TX_TAG_LO 0x04u      /* write: low tag word */
#define PTP_PREG_TX_TAG_HI 0x08u      /* write: high tag word */
#define PTP_PREG_TX_DATA 0x0cu        /* write: next 4 frame bytes */
#define PTP_PREG_TX_DONE_COUNT 0x10u  /* read: pending completion count */
#define PTP_PREG_TX_DONE_TAG_LO 0x14u /* read: head completion tag low */
#define PTP_PREG_TX_DONE_TAG_HI 0x18u /* read: head completion tag high */
#define PTP_PREG_TX_DONE_TS_LO 0x1cu  /* read: head timestamp low */
#define PTP_PREG_TX_DONE_TS_HI 0x20u  /* read: head timestamp high */
#define PTP_PREG_TX_DONE_POP 0x24u    /* write: pop head completion */
#define PTP_PREG_RX_AVAILABLE 0x28u   /* read: 1 if a frame is queued */
#define PTP_PREG_RX_TS_LO 0x2cu       /* read: head frame receive timestamp low */
#define PTP_PREG_RX_TS_HI 0x30u       /* read: head frame receive timestamp high */
#define PTP_PREG_RX_LEN 0x34u         /* read: head frame length */
#define PTP_PREG_RX_DATA 0x38u        /* read: next 4 bytes of head frame */

struct ptp_boot_info {
    uint64_t magic;
    uint64_t dev_base;
    uint64_t node_id;
    uint64_t ram_size;
    uint64_t initial_time_ns;
    uint64_t priority;
    uint64_t enabled_mask;
    uint64_t port_number[2];
    uint8_t clock_id[8];
    uint8_t mac[2][6];
    uint8_t reserved[8];
};

#endif
