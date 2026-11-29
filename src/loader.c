/* Strict ELF64 loader for identity-mapped x86-64 kernel guests. Validation is
 * completed before guest RAM is modified, so malformed files fail cleanly. */

#include <elf.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "loader.h"
#include "memory_layout.h"
#include "vmm.h"

#define MAX_PROGRAM_HEADERS 1024U

static bool file_range_valid(uint64_t offset, uint64_t length, size_t size) {
    return offset <= size && length <= size - offset;
}

static void read_program_header(const uint8_t *table, size_t index,
                                Elf64_Phdr *program) {
    memcpy(program, table + index * sizeof(*program), sizeof(*program));
}

static bool header_fits(size_t image_size) {
    if (image_size < sizeof(Elf64_Ehdr)) {
        fprintf(stderr, "ELF: file is smaller than the ELF64 header\n");
        return false;
    }
    return true;
}

static int validate_header(const Elf64_Ehdr *header, size_t image_size) {
    if (memcmp(header->e_ident, ELFMAG, SELFMAG) != 0) {
        fprintf(stderr, "ELF: invalid magic\n");
        return -1;
    }
    if (header->e_ident[EI_CLASS] != ELFCLASS64) {
        fprintf(stderr, "ELF: expected a 64-bit image\n");
        return -1;
    }
    if (header->e_ident[EI_DATA] != ELFDATA2LSB) {
        fprintf(stderr, "ELF: expected little-endian encoding\n");
        return -1;
    }
    if (header->e_ident[EI_VERSION] != EV_CURRENT
            || header->e_version != EV_CURRENT) {
        fprintf(stderr, "ELF: unsupported format version\n");
        return -1;
    }
    if (header->e_machine != EM_X86_64) {
        fprintf(stderr, "ELF: expected an x86-64 image\n");
        return -1;
    }
    if (header->e_type != ET_EXEC) {
        fprintf(stderr, "ELF: expected an executable image\n");
        return -1;
    }
    if (header->e_ehsize != sizeof(*header)
            || header->e_phentsize != sizeof(Elf64_Phdr)) {
        fprintf(stderr, "ELF: unsupported header layout\n");
        return -1;
    }
    if (header->e_phnum == 0 || header->e_phnum > MAX_PROGRAM_HEADERS) {
        fprintf(stderr, "ELF: invalid program-header count\n");
        return -1;
    }
    if (!file_range_valid(header->e_phoff,
                          (uint64_t)header->e_phnum * sizeof(Elf64_Phdr),
                          image_size)) {
        fprintf(stderr, "ELF: program-header table is outside the file\n");
        return -1;
    }
    return 0;
}

static int validate_segments(size_t mem_size, const uint8_t *table,
                             size_t image_size, const Elf64_Ehdr *header,
                             struct elf64_image_info *info) {
    bool entry_loaded = false;
    uint64_t previous_end = 0;

    for (size_t i = 0; i < header->e_phnum; i++) {
        Elf64_Phdr program;
        read_program_header(table, i, &program);

        if (program.p_type == PT_INTERP || program.p_type == PT_DYNAMIC) {
            fprintf(stderr, "ELF: dynamic linking is not supported\n");
            return -1;
        }
        if (program.p_type != PT_LOAD)
            continue;
        if (program.p_vaddr != program.p_paddr) {
            fprintf(stderr, "ELF: segment %zu is not identity-mapped\n", i);
            return -1;
        }
        if (program.p_align > 1
                && ((program.p_align & (program.p_align - 1)) != 0
                    || program.p_vaddr % program.p_align
                        != program.p_offset % program.p_align)) {
            fprintf(stderr, "ELF: segment %zu has invalid alignment\n", i);
            return -1;
        }
        if (program.p_memsz < program.p_filesz) {
            fprintf(stderr, "ELF: segment %zu has filesz larger than memsz\n",
                    i);
            return -1;
        }
        if (!file_range_valid(program.p_offset, program.p_filesz,
                              image_size)) {
            fprintf(stderr, "ELF: segment %zu data is outside the file\n", i);
            return -1;
        }
        if (!vm_range_fits(program.p_paddr, program.p_memsz, mem_size)) {
            fprintf(stderr, "ELF: segment %zu does not fit in guest RAM\n", i);
            return -1;
        }
        if (vm_boot_range_reserved(program.p_paddr, program.p_memsz)) {
            fprintf(stderr, "ELF: segment %zu overlaps bootstrap memory\n", i);
            return -1;
        }
        /* ELF orders PT_LOAD entries by virtual address. Enforcing that
         * contract makes overlap detection linear, including BSS ranges. */
        if (program.p_memsz == 0)
            continue;
        if (info->load_segments != 0 && program.p_paddr < previous_end) {
            fprintf(stderr, "ELF: segment %zu overlaps or is out of order\n", i);
            return -1;
        }
        previous_end = program.p_paddr + program.p_memsz;
        /* Validated load ranges are non-overlapping and bounded by mem_size. */
        info->load_segments++;
        info->file_bytes += program.p_filesz;
        info->zero_bytes += program.p_memsz - program.p_filesz;
        if ((program.p_flags & PF_X) != 0
                && header->e_entry >= program.p_paddr
                && header->e_entry - program.p_paddr < program.p_filesz) {
            entry_loaded = true;
        }
    }

    if (info->load_segments == 0) {
        fprintf(stderr, "ELF: image has no loadable segments\n");
        return -1;
    }
    if (!entry_loaded) {
        fprintf(stderr, "ELF: entry point is not in file-backed executable code\n");
        return -1;
    }
    return 0;
}

int elf64_inspect(const void *image_data, size_t image_size, size_t mem_size,
                  struct elf64_image_info *info) {
    const uint8_t *image = image_data;
    Elf64_Ehdr header;
    struct elf64_image_info result = {0};

    if (!image || !info) {
        fprintf(stderr, "ELF: invalid loader arguments\n");
        return -1;
    }
    if (!header_fits(image_size))
        return -1;
    memcpy(&header, image, sizeof(header));
    if (validate_header(&header, image_size) < 0
            || validate_segments(mem_size, image + header.e_phoff, image_size,
                                 &header, &result) < 0)
        return -1;
    result.entry = header.e_entry;
    *info = result;
    return 0;
}

int elf64_validate(const void *image, size_t image_size,
                    size_t mem_size, uint64_t *entry) {
    struct elf64_image_info info;

    if (!entry) {
        fprintf(stderr, "ELF: invalid loader arguments\n");
        return -1;
    }
    if (elf64_inspect(image, image_size, mem_size, &info) < 0)
        return -1;
    *entry = info.entry;
    return 0;
}

static void visit_segments(const uint8_t *table, size_t header_count,
                           elf64_segment_visitor visit, void *context) {
    for (size_t i = 0; i < header_count; i++) {
        Elf64_Phdr program;
        read_program_header(table, i, &program);
        if (program.p_type != PT_LOAD || program.p_memsz == 0)
            continue;
        const struct elf64_load_segment segment = {
            .header_index = i,
            .guest_start = program.p_paddr,
            .file_offset = program.p_offset,
            .file_size = program.p_filesz,
            .memory_size = program.p_memsz,
            .readable = (program.p_flags & PF_R) != 0,
            .writable = (program.p_flags & PF_W) != 0,
            .executable = (program.p_flags & PF_X) != 0,
        };
        visit(&segment, context);
    }
}

int elf64_visit_load_segments(const void *image_data, size_t image_size,
                              size_t mem_size, elf64_segment_visitor visit,
                              void *context) {
    struct elf64_image_info info;
    const uint8_t *image = image_data;
    Elf64_Ehdr header;

    if (!visit || elf64_inspect(image, image_size, mem_size, &info) < 0)
        return -1;
    memcpy(&header, image, sizeof(header));
    visit_segments(image + header.e_phoff, header.e_phnum, visit, context);
    return 0;
}

static int read_exact_at(int fd, void *data, size_t size, off_t offset) {
    uint8_t *next = data;
    while (size > 0) {
        ssize_t got = pread(fd, next, size, offset);
        if (got < 0 && errno == EINTR)
            continue;
        if (got < 0) {
            perror("read ELF metadata");
            return -1;
        }
        if (got == 0) {
            fprintf(stderr, "ELF: unexpected end of file reading metadata\n");
            return -1;
        }
        next += got;
        size -= (size_t)got;
        offset += got;
    }
    return 0;
}

static void copy_segment(const struct elf64_load_segment *segment, void *context) {
    struct elf64_load_segment **next = context;
    **next = *segment;
    (*next)++;
}

int elf64_inspect_fd(int fd, size_t image_size, size_t mem_size,
                     struct elf64_image_info *info,
                     struct elf64_load_segment **out_segments) {
    Elf64_Ehdr header;
    struct elf64_image_info result = {0};
    struct elf64_load_segment *segments = NULL;

    if (!info) {
        fprintf(stderr, "ELF: invalid loader arguments\n");
        return -1;
    }
    if (!header_fits(image_size) || read_exact_at(fd, &header, sizeof(header), 0) < 0
            || validate_header(&header, image_size) < 0)
        return -1;

    size_t bytes = header.e_phnum * sizeof(Elf64_Phdr);
    uint8_t *table = malloc(bytes);
    if (!table) {
        perror("malloc ELF program headers");
        return -1;
    }
    if (read_exact_at(fd, table, bytes, (off_t)header.e_phoff) < 0
            || validate_segments(mem_size, table, image_size, &header, &result) < 0) {
        free(table);
        return -1;
    }

    if (out_segments) {
        segments = malloc(result.load_segments * sizeof(*segments));
        if (!segments) {
            perror("malloc ELF load segments");
            free(table);
            return -1;
        }
        struct elf64_load_segment *next = segments;
        visit_segments(table, header.e_phnum, copy_segment, &next);
        *out_segments = segments;
    }
    free(table);
    result.entry = header.e_entry;
    *info = result;
    return 0;
}

int elf64_load(struct vm *vm, const void *image_data, size_t image_size,
               uint64_t *entry) {
    const uint8_t *image = image_data;
    Elf64_Ehdr header;
    uint64_t validated_entry;

    if (!vm || !vm->mem || vm->mem == MAP_FAILED || !entry) {
        fprintf(stderr, "ELF: invalid loader arguments\n");
        return -1;
    }
    if (elf64_validate(image, image_size, vm->mem_size, &validated_entry) < 0)
        return -1;
    memcpy(&header, image, sizeof(header));

    for (size_t i = 0; i < header.e_phnum; i++) {
        Elf64_Phdr program;
        read_program_header(image + header.e_phoff, i, &program);

        if (program.p_type != PT_LOAD || program.p_memsz == 0)
            continue;
        memcpy(vm->mem + program.p_paddr, image + program.p_offset,
               (size_t)program.p_filesz);
        memset(vm->mem + program.p_paddr + program.p_filesz, 0,
               (size_t)(program.p_memsz - program.p_filesz));
    }

    *entry = validated_entry;
    return 0;
}
