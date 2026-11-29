#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "loader.h"

#define NUTSHELL_HANDOFF_ADDRESS 0x70000U
#define NUTSHELL_HEADER_WINDOW   32768U

struct nutshell_memory_range {
    uint64_t address, length;
    uint32_t type, reserved;
};

/* Little-endian register preamble followed by a Multiboot2 info structure.
 * The record is loaded at NUTSHELL_HANDOFF_ADDRESS by the test trampoline. */
struct nutshell_handoff {
    uint32_t entry, eax, ebx, eflags;
    uint32_t info_size, info_reserved;
    uint32_t map_tag, map_size, entry_size, entry_version;
    struct nutshell_memory_range memory[2];
    uint32_t end_tag, end_size;
};

/* The ELF entry and segments must have passed the normal loader checks. */
bool nutshell_build_handoff(const unsigned char *prefix, size_t prefix_size,
                            size_t guest_ram, const struct elf64_image_info *info,
                            const struct elf64_load_segment *segments,
                            struct nutshell_handoff *out);
