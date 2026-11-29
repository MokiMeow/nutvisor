#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

struct vm;

struct elf64_image_info {
    uint64_t entry;
    size_t load_segments;
    uint64_t file_bytes;
    uint64_t zero_bytes;
};

struct elf64_load_segment {
    size_t header_index;
    uint64_t guest_start;
    uint64_t file_offset;
    uint64_t file_size;
    uint64_t memory_size;
    bool readable;
    bool writable;
    bool executable;
};

typedef void (*elf64_segment_visitor)(const struct elf64_load_segment *, void *);

/* Validate without KVM or guest RAM. Output is unchanged on failure. */
int elf64_inspect(const void *image, size_t image_size, size_t mem_size,
                  struct elf64_image_info *info);
/* Inspect a regular file using its size from fstat. Outputs are unchanged
 * on failure. On success, the caller frees any requested segment array. */
int elf64_inspect_fd(int fd, size_t image_size, size_t mem_size,
                     struct elf64_image_info *info,
                     struct elf64_load_segment **out_segments);
int elf64_validate(const void *image, size_t image_size, size_t mem_size,
                    uint64_t *entry);

/* Visit nonempty PT_LOAD segments after the entire image has validated. */
int elf64_visit_load_segments(const void *image, size_t image_size, size_t mem_size,
                              elf64_segment_visitor visit, void *context);

/* Image storage must not overlap guest RAM. Failed validation changes neither
 * guest RAM nor entry. Only static, identity-mapped ELF64 guests are supported. */
int elf64_load(struct vm *vm, const void *image, size_t image_size,
               uint64_t *entry);
