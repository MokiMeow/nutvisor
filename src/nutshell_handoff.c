#include <string.h>

#include "nutshell_handoff.h"

#define ONE_MIB             0x100000U
#define MULTIBOOT2_HEADER   0xe85250d6U
#define MULTIBOOT2_BOOT     0x36d76289U
#define MULTIBOOT2_MEMORY   6U
#define MEMORY_AVAILABLE   1U
#define MEMORY_RESERVED    2U

_Static_assert(sizeof(struct nutshell_memory_range) == 24, "Multiboot2 map layout");
_Static_assert(offsetof(struct nutshell_handoff, info_size) == 16, "register layout");
_Static_assert(sizeof(struct nutshell_handoff) == 96, "handoff layout");

static bool has_nutshell_header(const unsigned char *prefix, size_t size) {
    /* The owned kernel has an i386 header with just the required end tag. */
    const uint32_t header[] = {
        MULTIBOOT2_HEADER, 0, 24, 0U - (MULTIBOOT2_HEADER + 24), 0, 8,
    };
    if (size > NUTSHELL_HEADER_WINDOW)
        size = NUTSHELL_HEADER_WINDOW;
    if (size < sizeof(header))
        return false;
    for (size_t offset = 0; offset <= size - sizeof(header); offset += 8) {
        if (memcmp(prefix + offset, header, sizeof(header)) == 0)
            return true;
    }
    return false;
}

bool nutshell_build_handoff(const unsigned char *prefix, size_t prefix_size,
                            size_t guest_ram, const struct elf64_image_info *info,
                            const struct elf64_load_segment *segments,
                            struct nutshell_handoff *out) {
    if (guest_ram <= ONE_MIB || guest_ram > UINT32_MAX || info->entry > UINT32_MAX
            || !has_nutshell_header(prefix, prefix_size))
        return false;
    for (size_t i = 0; i < info->load_segments; i++) {
        if (segments[i].guest_start < ONE_MIB)
            return false;
    }

    *out = (struct nutshell_handoff) {
        .entry = (uint32_t)info->entry,
        .eax = MULTIBOOT2_BOOT,
        .ebx = NUTSHELL_HANDOFF_ADDRESS + offsetof(struct nutshell_handoff, info_size),
        .eflags = 0x2,
        .info_size = sizeof(*out) - offsetof(struct nutshell_handoff, info_size),
        .map_tag = MULTIBOOT2_MEMORY,
        .map_size = 16 + sizeof(out->memory),
        .entry_size = sizeof(out->memory[0]),
        .memory = {
            { .address = 0, .length = ONE_MIB, .type = MEMORY_RESERVED },
            { .address = ONE_MIB, .length = guest_ram - ONE_MIB, .type = MEMORY_AVAILABLE },
        },
        .end_size = 8,
    };
    return true;
}
