/* nutvisor entry point: load a guest image from a file and run it. */

#include <stdbool.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "loader.h"
#include "memory_layout.h"
#include "nutshell_handoff.h"
#include "vmm.h"

#define REAL_GUEST_LOAD_ADDR 0x1000ULL
#define LONG_GUEST_LOAD_ADDR 0x100000ULL
#define MIB_BYTES            (1U << 20)
#define MAX_GUEST_RAM_MIB    64U
#define MAX_IMAGE_SIZE       (128U << 20) /* Includes ELF debug/file metadata. */

enum guest_mode {
    GUEST_MODE_REAL,
    GUEST_MODE_LONG,
    GUEST_MODE_ELF,
};

enum inspection {
    INSPECT_NONE,
    INSPECT_TEXT,
    INSPECT_MAP,
    INSPECT_JSON,
    EXPORT_NUTSHELL_HANDOFF,
};

static int has_suffix(const char *text, const char *suffix) {
    size_t text_len = strlen(text);
    size_t suffix_len = strlen(suffix);

    return text_len >= suffix_len
        && strcmp(text + text_len - suffix_len, suffix) == 0;
}

static int open_image(const char *path, long *size) {
    /* Open once and inspect the same descriptor that will be read. */
    int fd = open(path, O_RDONLY | O_NONBLOCK | O_CLOEXEC | O_NOCTTY);
    if (fd < 0) { perror(path); return -1; }

    struct stat file;
    if (fstat(fd, &file) < 0) {
        perror("fstat guest image");
        close(fd);
        return -1;
    }
    if (!S_ISREG(file.st_mode)) {
        fprintf(stderr, "%s: guest image must be a regular file\n", path);
        close(fd);
        return -1;
    }
    if (file.st_size <= 0) {
        fprintf(stderr, "%s: guest image is empty\n", path);
        close(fd);
        return -1;
    }
    /* Bound host allocation before reading even a sparse or padded image. */
    if (file.st_size > MAX_IMAGE_SIZE) {
        fprintf(stderr, "%s: guest image exceeds the 128 MiB file limit\n", path);
        close(fd);
        return -1;
    }
    *size = (long)file.st_size;
    return fd;
}

static unsigned char *read_file(int fd, const char *path, size_t size) {
    FILE *f = fdopen(fd, "rb");
    if (!f) {
        perror("fdopen guest image");
        close(fd);
        return NULL;
    }

    unsigned char *buf = malloc(size);
    if (!buf) {
        perror("malloc guest image");
        fclose(f);
        return NULL;
    }
    if (fread(buf, 1, size, f) != size) {
        if (ferror(f))
            perror("read guest image");
        else
            fprintf(stderr, "%s: unexpected end of file\n", path);
        free(buf);
        fclose(f);
        return NULL;
    }
    fclose(f);
    return buf;
}

static void usage(FILE *stream, const char *name) {
    fprintf(stream,
            "usage: %s [--check|--check-map|--check-json] [--real|--long|--elf] [--ram-mib N] [--] [guest-image]\n"
            "       %s --probe-kvm\n"
            "       %s --export-nutshell-handoff [--ram-mib N] kernel.bin\n"
            "  --check      validate and show load details without opening /dev/kvm\n"
            "  --check-map  validate and show loaded guest ranges without opening /dev/kvm\n"
            "  --check-json validate and emit a JSON load map without opening /dev/kvm\n"
            "  --probe-kvm  report the local KVM interface without creating a VM\n"
            "  --export-nutshell-handoff write the binary Multiboot2 handoff to stdout\n"
            "  --ram-mib N  set guest RAM in MiB (1 to 64, default 64)\n"
            "  --help       show this help\n", name, name, name);
}

static enum inspection parse_inspection(const char *option) {
    if (strcmp(option, "--check") == 0)
        return INSPECT_TEXT;
    if (strcmp(option, "--check-map") == 0)
        return INSPECT_MAP;
    if (strcmp(option, "--check-json") == 0)
        return INSPECT_JSON;
    if (strcmp(option, "--export-nutshell-handoff") == 0)
        return EXPORT_NUTSHELL_HANDOFF;
    return INSPECT_NONE;
}

static unsigned long parse_ram_mib(const char *text) {
    char *end;
    if (*text < '0' || *text > '9')
        return 0;
    unsigned long value = strtoul(text, &end, 10);
    return *end == '\0' && value <= MAX_GUEST_RAM_MIB ? value : 0;
}

static void print_segment(const struct elf64_load_segment *segment) {
    printf("LOAD[%zu] guest=[0x%llx,0x%llx) file=[0x%llx,0x%llx)"
           " zero_bytes=%llu elf_flags=%c%c%c\n",
           segment->header_index, (unsigned long long)segment->guest_start,
           (unsigned long long)(segment->guest_start + segment->memory_size),
           (unsigned long long)segment->file_offset,
           (unsigned long long)(segment->file_offset + segment->file_size),
           (unsigned long long)(segment->memory_size - segment->file_size),
           segment->readable ? 'r' : '-', segment->writable ? 'w' : '-',
           segment->executable ? 'x' : '-');
}

static void print_json_segment(const struct elf64_load_segment *segment) {
    printf("{\"header_index\":%zu,\"guest_start\":%llu,\"guest_end\":%llu,"
           "\"file_start\":%llu,\"file_end\":%llu,\"zero_bytes\":%llu,"
           "\"elf_flags\":\"%c%c%c\"}",
           segment->header_index, (unsigned long long)segment->guest_start,
           (unsigned long long)(segment->guest_start + segment->memory_size),
           (unsigned long long)segment->file_offset,
           (unsigned long long)(segment->file_offset + segment->file_size),
           (unsigned long long)(segment->memory_size - segment->file_size),
           segment->readable ? 'r' : '-', segment->writable ? 'w' : '-',
           segment->executable ? 'x' : '-');
}

static void print_json_map(enum guest_mode mode, size_t guest_ram, uint64_t entry,
                           size_t len, const struct elf64_image_info *info,
                           const struct elf64_load_segment *segments) {
    printf("{\"schema_version\":1,\"format\":\"%s\",\"mode\":\"%s\",\"entry\":%llu,"
           "\"image_bytes\":%zu,\"guest_ram_bytes\":%zu,\"segments\":[",
           mode == GUEST_MODE_ELF ? "elf64" : "flat",
           mode == GUEST_MODE_REAL ? "real16" : "long64",
           (unsigned long long)entry, len, guest_ram);
    if (mode == GUEST_MODE_ELF) {
        for (size_t i = 0; i < info->load_segments; i++) {
            if (i > 0)
                putchar(',');
            print_json_segment(&segments[i]);
        }
    } else {
        printf("{\"header_index\":0,\"guest_start\":%llu,\"guest_end\":%llu,"
               "\"file_start\":0,\"file_end\":%zu,\"zero_bytes\":0,\"elf_flags\":null}",
               (unsigned long long)entry, (unsigned long long)(entry + len), len);
    }
    printf("],\"reserved\":[");
    if (mode != GUEST_MODE_REAL)
        printf("{\"name\":\"bootstrap-tables\",\"guest_start\":%llu,\"guest_end\":%llu},"
               "{\"name\":\"bootstrap-stack\",\"guest_start\":%llu,\"guest_end\":%llu}",
               VM_PAGE_TABLE_PML4, VM_BOOT_TABLES_END,
               VM_LONG_MODE_STACK - VM_STACK_SIZE, VM_LONG_MODE_STACK);
    puts("]}");
}

static int finish_inspection(int status) {
    if (fflush(stdout) == EOF || ferror(stdout)) {
        fprintf(stderr, "nutvisor: could not write inspection output\n");
        return 1;
    }
    return status < 0 ? 1 : 0;
}

static int export_nutshell_handoff(int fd, const char *path, size_t len,
                                   size_t guest_ram) {
    struct elf64_image_info info;
    struct elf64_load_segment *segments;
    if (elf64_inspect_fd(fd, len, guest_ram, &info, &segments) < 0) {
        close(fd);
        return 1;
    }
    size_t prefix_size = len > NUTSHELL_HEADER_WINDOW ? NUTSHELL_HEADER_WINDOW : len;
    unsigned char *prefix = read_file(fd, path, prefix_size);
    if (!prefix) {
        free(segments);
        return 1;
    }
    struct nutshell_handoff handoff;
    bool valid = nutshell_build_handoff(prefix, prefix_size, guest_ram,
                                         &info, segments, &handoff);
    free(prefix);
    free(segments);
    if (!valid) {
        fprintf(stderr, "nutvisor: expected a Nutshell ELF with a minimal i386 Multiboot2 header"
                        " and load segments at or above 1 MiB\n");
        return 1;
    }
    int status = fwrite(&handoff, sizeof(handoff), 1, stdout) == 1 ? 0 : -1;
    return finish_inspection(status);
}

static bool flat_image_valid(enum guest_mode mode, uint64_t load_addr,
                             size_t len, size_t guest_ram) {
    if (vm_range_fits(load_addr, len, guest_ram)
            && (mode != GUEST_MODE_LONG || !vm_boot_range_reserved(load_addr, len)))
        return true;
    fprintf(stderr, "guest image exceeds RAM or overlaps bootstrap memory\n");
    return false;
}

static int print_inspection(enum inspection inspection, enum guest_mode mode,
                            long len, size_t guest_ram, uint64_t entry,
                            const struct elf64_image_info *info,
                            const struct elf64_load_segment *segments) {
    if (inspection == INSPECT_JSON) {
        print_json_map(mode, guest_ram, entry, (size_t)len, info, segments);
    } else {
        printf("nutvisor: image valid, entry=0x%llx\n", (unsigned long long)entry);
        printf("nutvisor: format=%s mode=%s image_bytes=%ld guest_ram_bytes=%zu\n",
               mode == GUEST_MODE_ELF ? "elf64" : "flat",
               mode == GUEST_MODE_REAL ? "real16" : "long64", len, guest_ram);
        if (mode == GUEST_MODE_ELF)
            printf("nutvisor: load_segments=%zu load_file_bytes=%llu load_zero_bytes=%llu\n",
                   info->load_segments, (unsigned long long)info->file_bytes,
                   (unsigned long long)info->zero_bytes);
        if (inspection == INSPECT_MAP) {
            /* A sparse ELF can need much more RAM than the sum of its segments. */
            uint64_t end = mode == GUEST_MODE_ELF ? 0 : entry + (uint64_t)len;
            if (mode == GUEST_MODE_ELF) {
                for (size_t i = 0; i < info->load_segments; i++) {
                    uint64_t limit = segments[i].guest_start + segments[i].memory_size;
                    if (limit > end)
                        end = limit;
                }
            }
            uint64_t required = end;
            if (mode != GUEST_MODE_REAL && required < VM_LONG_MODE_MIN_RAM)
                required = VM_LONG_MODE_MIN_RAM;
            printf("nutvisor: minimum_ram_mib=%llu trailing_bytes=%llu\n",
                   (unsigned long long)((required + MIB_BYTES - 1) / MIB_BYTES),
                   (unsigned long long)(guest_ram - required));
            if (mode == GUEST_MODE_ELF) {
                for (size_t i = 0; i < info->load_segments; i++)
                    print_segment(&segments[i]);
            } else {
                printf("LOAD[0] guest=[0x%llx,0x%llx) file=[0x0,0x%lx) zero_bytes=0\n",
                       (unsigned long long)entry,
                       (unsigned long long)(entry + (uint64_t)len),
                       (unsigned long)len);
            }
            if (mode != GUEST_MODE_REAL) {
                printf("RESERVED bootstrap-tables guest=[0x%llx,0x%llx)\n",
                       VM_PAGE_TABLE_PML4, VM_BOOT_TABLES_END);
                printf("RESERVED bootstrap-stack guest=[0x%llx,0x%llx)\n",
                       VM_LONG_MODE_STACK - VM_STACK_SIZE, VM_LONG_MODE_STACK);
            }
        }
    }
    return finish_inspection(0);
}

int main(int argc, char **argv) {
    const char *path = "guests/kernel/kernel.elf";
    enum guest_mode mode = GUEST_MODE_ELF;
    enum inspection inspection = INSPECT_NONE;
    bool explicit_mode = false;
    unsigned long ram_mib = 0;
    int arg = 1;

    if (argc == 2 && strcmp(argv[1], "--probe-kvm") == 0)
        return finish_inspection(vm_probe_host());

    for (; arg < argc && argv[arg][0] == '-'; arg++) {
        const char *option = argv[arg];
        if (strcmp(option, "--") == 0) {
            arg++;
            break;
        }
        if (strcmp(option, "--help") == 0) {
            usage(stdout, argv[0]);
            return 0;
        }
        enum inspection requested = parse_inspection(option);
        if (requested != INSPECT_NONE && inspection == INSPECT_NONE) {
            inspection = requested;
        } else if (strcmp(option, "--ram-mib") == 0
                && ram_mib == 0 && arg + 1 < argc) {
            ram_mib = parse_ram_mib(argv[++arg]);
            if (ram_mib == 0) {
                fprintf(stderr, "nutvisor: --ram-mib requires an integer from 1 to 64\n");
                return 2;
            }
        } else if (!explicit_mode && (strcmp(option, "--real") == 0
                    || strcmp(option, "--long") == 0
                    || strcmp(option, "--elf") == 0)) {
            explicit_mode = true;
            mode = strcmp(option, "--elf") == 0 ? GUEST_MODE_ELF
                : strcmp(option, "--long") == 0 ? GUEST_MODE_LONG
                : GUEST_MODE_REAL;
        } else {
            usage(stderr, argv[0]);
            return 2;
        }
    }
    if (argc - arg > 1 || (explicit_mode && arg == argc)
            || (inspection == EXPORT_NUTSHELL_HANDOFF
                && (arg == argc || (explicit_mode && mode != GUEST_MODE_ELF)))) {
        usage(stderr, argv[0]);
        return 2;
    }
    if (arg < argc) {
        path = argv[arg];
        if (!explicit_mode)
            mode = (inspection == EXPORT_NUTSHELL_HANDOFF || has_suffix(path, ".elf"))
                ? GUEST_MODE_ELF : GUEST_MODE_REAL;
    }

    size_t guest_ram = (ram_mib == 0 ? MAX_GUEST_RAM_MIB : ram_mib) * MIB_BYTES;
    if (mode != GUEST_MODE_REAL && guest_ram < VM_LONG_MODE_MIN_RAM) {
        fprintf(stderr, "nutvisor: long mode requires at least %llu bytes of guest RAM\n",
                VM_LONG_MODE_MIN_RAM);
        return 1;
    }

    uint64_t load_addr = mode == GUEST_MODE_LONG
        ? LONG_GUEST_LOAD_ADDR : REAL_GUEST_LOAD_ADDR;
    long len;
    int fd = open_image(path, &len);
    if (fd < 0)
        return 1;
    if (inspection == EXPORT_NUTSHELL_HANDOFF)
        return export_nutshell_handoff(fd, path, (size_t)len, guest_ram);
    if (inspection != INSPECT_NONE && mode == GUEST_MODE_ELF) {
        struct elf64_image_info info;
        struct elf64_load_segment *segments = NULL;
        struct elf64_load_segment **map = inspection == INSPECT_TEXT ? NULL : &segments;
        int status = elf64_inspect_fd(fd, (size_t)len, guest_ram, &info, map);
        close(fd);
        if (status < 0)
            return 1;
        status = print_inspection(inspection, mode, len, guest_ram, info.entry,
                                  &info, segments);
        free(segments);
        return status;
    }

    unsigned char *code = read_file(fd, path, (size_t)len);
    if (!code)
        return 1;

    uint64_t entry = load_addr;
    bool valid = mode == GUEST_MODE_ELF
        ? elf64_validate(code, (size_t)len, guest_ram, &entry) == 0
        : flat_image_valid(mode, load_addr, (size_t)len, guest_ram);
    if (!valid) {
        free(code);
        return 1;
    }
    if (inspection != INSPECT_NONE) {
        free(code);
        return print_inspection(inspection, mode, len, guest_ram, entry, NULL, NULL);
    }

    struct vm vm;
    int rc = VM_RUN_ERROR;
    int loaded = -1;

    if (vm_create(&vm, guest_ram) == 0) {
        if (mode == GUEST_MODE_ELF)
            loaded = elf64_load(&vm, code, (size_t)len, &entry);
        else
            loaded = vm_load_guest(&vm, load_addr, code, (size_t)len);
    }

    if (loaded == 0
            && (mode == GUEST_MODE_REAL
                ? vm_set_real_mode(&vm, entry)
                : vm_set_long_mode(&vm, entry)) == 0) {
        const char *mode_name = mode == GUEST_MODE_REAL
            ? "16-bit real" : "64-bit long";

        fprintf(stderr, "nutvisor: running %s (%ld bytes) in %s mode%s\n",
                path, len, mode_name,
                mode == GUEST_MODE_ELF ? " from ELF" : "");
        rc = vm_run(&vm);
        if (rc == VM_RUN_HALTED)
            fprintf(stderr, "nutvisor: guest halted cleanly\n");
        else if (rc == VM_RUN_EXITED)
            fprintf(stderr, "nutvisor: guest exited cleanly\n");
    }

    vm_destroy(&vm);
    free(code);
    return rc >= 0 ? 0 : 1;
}
