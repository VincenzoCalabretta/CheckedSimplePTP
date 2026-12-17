/*
 * Minimal freestanding raw-profile writer for Clang source-based coverage.
 *
 * This file is compiled without coverage instrumentation. It emits the small
 * subset of LLVM's raw instrumentation profile format needed by coverage-only
 * instrumentation: no binary ids, value profiles, bitmaps, or vtables.
 * Format reference: LLVM 21 InstrProfData.inc and InstrProfilingWriter.c.
 */
#include "../platform/boot.h"

#include <stddef.h>
#include <stdint.h>

#define PTP_COV_CAPACITY (64u * 1024u)
#define PTP_RAW_MAGIC_64 0xff6c70726f667281ULL
#define PTP_RAW_VERSION 10ULL
#define PTP_VALUE_KIND_LAST 2ULL

struct raw_header {
    uint64_t magic;
    uint64_t version;
    uint64_t binary_ids_size;
    uint64_t num_data;
    uint64_t padding_before_counters;
    uint64_t num_counters;
    uint64_t padding_after_counters;
    uint64_t num_bitmap_bytes;
    uint64_t padding_after_bitmap;
    uint64_t names_size;
    uint64_t counters_delta;
    uint64_t bitmap_delta;
    uint64_t names_delta;
    uint64_t num_vtables;
    uint64_t vnames_size;
    uint64_t value_kind_last;
};

_Static_assert(sizeof(struct raw_header) == 128u, "raw header layout");
_Static_assert(sizeof(struct raw_header) == 16u * sizeof(uint64_t), "raw header size");

/* LLVM's per-function __llvm_profile_data record for 64-bit coverage. */
struct raw_data {
    uint64_t name_ref;
    uint64_t func_hash;
    uint64_t counter_ptr;
    uint64_t bitmap_ptr;
    uint64_t function_pointer;
    uint64_t values;
    uint32_t num_counters;
    uint16_t num_value_sites[3];
    uint32_t num_bitmap_bytes;
};

_Static_assert(sizeof(struct raw_data) == 64u, "profile data record layout");

extern uint32_t guest_mmio_read(uint32_t offset);
extern void guest_mmio_write(uint32_t offset, uint32_t value);

extern const unsigned char __start___llvm_prf_data[];
extern const unsigned char __stop___llvm_prf_data[];
extern const unsigned char __start___llvm_prf_cnts[];
extern const unsigned char __stop___llvm_prf_cnts[];
extern const unsigned char __start___llvm_prf_bits[];
extern const unsigned char __stop___llvm_prf_bits[];
extern const unsigned char __start___llvm_prf_names[];
extern const unsigned char __stop___llvm_prf_names[];

static uint8_t cov_buffer[PTP_COV_CAPACITY];

__attribute__((no_profile_instrument_function)) static void store_u64(
    uint8_t *dst, uint64_t value)
{
    for (unsigned i = 0; i < 8u; i++) {
        dst[i] = (uint8_t)(value >> (i * 8u));
    }
}

__attribute__((no_profile_instrument_function)) static uint64_t align8(uint64_t n)
{
    return (n + 7u) & ~7ULL;
}

__attribute__((no_profile_instrument_function)) static void copy_bytes(
    uint8_t *dst, const uint8_t *src, uint64_t len)
{
    for (uint64_t i = 0; i < len; i++) {
        dst[i] = src[i];
    }
}

__attribute__((no_profile_instrument_function)) static void zero_bytes(
    uint8_t *dst, uint64_t len)
{
    for (uint64_t i = 0; i < len; i++) {
        dst[i] = 0u;
    }
}

__attribute__((no_profile_instrument_function)) void guest_cov_emit(void)
{
    const uint64_t data_size = (uint64_t)(__stop___llvm_prf_data - __start___llvm_prf_data);
    const uint64_t cnts_size = (uint64_t)(__stop___llvm_prf_cnts - __start___llvm_prf_cnts);
    const uint64_t bitmap_size = (uint64_t)(__stop___llvm_prf_bits - __start___llvm_prf_bits);
    const uint64_t names_size = (uint64_t)(__stop___llvm_prf_names - __start___llvm_prf_names);
    const uint64_t pad_after_counters = align8(cnts_size) - cnts_size;
    const uint64_t pad_after_bitmap = align8(bitmap_size) - bitmap_size;
    const uint64_t pad_after_names = align8(names_size) - names_size;
    const uint64_t total = sizeof(struct raw_header) + data_size + cnts_size +
                           pad_after_counters + bitmap_size + pad_after_bitmap +
                           names_size + pad_after_names;

    if (total > (uint64_t)guest_mmio_read(PTP_REG_COV_SIZE) ||
        total > sizeof(cov_buffer)) {
        return;
    }

    zero_bytes(cov_buffer, total);
    store_u64(cov_buffer + 0u, PTP_RAW_MAGIC_64);
    store_u64(cov_buffer + 8u, PTP_RAW_VERSION);
    store_u64(cov_buffer + 16u, 0u); /* binary ids */
    store_u64(cov_buffer + 24u, data_size / sizeof(struct raw_data));
    store_u64(cov_buffer + 32u, 0u); /* padding before counters */
    store_u64(cov_buffer + 40u, cnts_size / 8u);
    store_u64(cov_buffer + 48u, pad_after_counters);
    store_u64(cov_buffer + 56u, bitmap_size);
    store_u64(cov_buffer + 64u, pad_after_bitmap);
    store_u64(cov_buffer + 72u, names_size);
    store_u64(cov_buffer + 80u, (uint64_t)(uintptr_t)__start___llvm_prf_cnts -
                                    (uint64_t)(uintptr_t)__start___llvm_prf_data);
    store_u64(cov_buffer + 88u, (uint64_t)(uintptr_t)__start___llvm_prf_bits -
                                    (uint64_t)(uintptr_t)__start___llvm_prf_data);
    store_u64(cov_buffer + 96u, (uint64_t)(uintptr_t)__start___llvm_prf_names);
    store_u64(cov_buffer + 104u, 0u); /* vtables */
    store_u64(cov_buffer + 112u, 0u); /* vtable names */
    store_u64(cov_buffer + 120u, PTP_VALUE_KIND_LAST);

    uint64_t offset = sizeof(struct raw_header);
    copy_bytes(cov_buffer + offset, __start___llvm_prf_data, data_size);
    offset += data_size;
    copy_bytes(cov_buffer + offset, __start___llvm_prf_cnts, cnts_size);
    offset += cnts_size + pad_after_counters;
    copy_bytes(cov_buffer + offset, __start___llvm_prf_bits, bitmap_size);
    offset += bitmap_size + pad_after_bitmap;
    copy_bytes(cov_buffer + offset, __start___llvm_prf_names, names_size);

    for (uint64_t i = 0; i < total; i += 4u) {
        uint32_t word = 0;
        for (unsigned j = 0; j < 4u && (i + j) < total; j++) {
            word |= (uint32_t)cov_buffer[i + j] << (j * 8u);
        }
        guest_mmio_write(PTP_REG_COV_DATA, word);
    }
    guest_mmio_write(PTP_REG_COV_DONE, (uint32_t)total);
}
