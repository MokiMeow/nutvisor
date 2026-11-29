/* Host-only loader regression tests. Never opens /dev/kvm. */
#include <assert.h>
#include <elf.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

#include "loader.h"
#include "memory_layout.h"
#include "nutshell_handoff.h"
#include "vmm.h"

#define IMAGE_SIZE 1024U
#define RAM_SIZE (16U << 20)
#define LOAD_ADDR 0x100000U

static unsigned char image[IMAGE_SIZE];
static unsigned char *ram;
static unsigned int cases;

static Elf64_Ehdr header(void) {
    Elf64_Ehdr h;
    memcpy(&h, image, sizeof(h));
    return h;
}

static void set_header(Elf64_Ehdr h) {
    memcpy(image, &h, sizeof(h));
}

static Elf64_Phdr segment(unsigned int index) {
    Elf64_Phdr p;
    memcpy(&p, image + sizeof(Elf64_Ehdr) + index * sizeof(p), sizeof(p));
    return p;
}

static void set_segment(unsigned int index, Elf64_Phdr p) {
    memcpy(image + sizeof(Elf64_Ehdr) + index * sizeof(p), &p, sizeof(p));
}

static void fixture(void) {
    memset(image, 0, sizeof(image));
    Elf64_Ehdr h = {
        .e_type = ET_EXEC, .e_machine = EM_X86_64, .e_version = EV_CURRENT,
        .e_entry = LOAD_ADDR, .e_phoff = sizeof(h), .e_ehsize = sizeof(h),
        .e_phentsize = sizeof(Elf64_Phdr), .e_phnum = 1,
    };
    memcpy(h.e_ident, ELFMAG, SELFMAG);
    h.e_ident[EI_CLASS] = ELFCLASS64;
    h.e_ident[EI_DATA] = ELFDATA2LSB;
    h.e_ident[EI_VERSION] = EV_CURRENT;
    set_header(h);
    set_segment(0, (Elf64_Phdr) {
        .p_type = PT_LOAD, .p_flags = PF_R | PF_X,
        .p_offset = 512, .p_vaddr = LOAD_ADDR, .p_paddr = LOAD_ADDR,
        .p_filesz = 16, .p_memsz = 32, .p_align = 1,
    });
    memset(image + 512, 0xCC, 16);
}

static void reject(size_t size) {
    struct vm vm = { .mem = ram, .mem_size = RAM_SIZE };
    uint64_t entry = UINT64_MAX;
    memset(ram, 0xA5, RAM_SIZE);
    assert(elf64_validate(image, size, RAM_SIZE, &entry) == -1);
    assert(entry == UINT64_MAX);
    assert(elf64_load(&vm, image, size, &entry) == -1);
    assert(entry == UINT64_MAX);
    /* Check the entire mapping: a late failure must not leave partial loads. */
    for (size_t i = 0; i < RAM_SIZE; i++)
        assert(ram[i] == 0xA5);
    cases++;
}

static void accept(void) {
    struct vm vm = { .mem = ram, .mem_size = RAM_SIZE };
    uint64_t entry = 0;
    memset(ram, 0xA5, RAM_SIZE);
    assert(elf64_load(&vm, image, sizeof(image), &entry) == 0);
    assert(entry == header().e_entry);
    cases++;
}

static void expect_load_info(size_t segments, uint64_t file_bytes,
                             uint64_t zero_bytes) {
    struct elf64_image_info info;
    assert(elf64_inspect(image, sizeof(image), RAM_SIZE, &info) == 0);
    assert(info.entry == header().e_entry);
    assert(info.load_segments == segments);
    assert(info.file_bytes == file_bytes);
    assert(info.zero_bytes == zero_bytes);
}

static void record_segment(const struct elf64_load_segment *segment, void *context) {
    struct elf64_load_segment *segments = context;
    assert(segment->header_index < 2);
    segments[segment->header_index] = *segment;
}

static void test_load_map(void) {
    fixture();
    Elf64_Ehdr h = header();
    h.e_phnum = 2;
    set_header(h);
    set_segment(1, (Elf64_Phdr) {
        .p_type = PT_LOAD, .p_flags = PF_R | PF_W, .p_offset = 0,
        .p_vaddr = LOAD_ADDR + 0x1000, .p_paddr = LOAD_ADDR + 0x1000,
        .p_filesz = 0, .p_memsz = 64, .p_align = 1,
    });
    struct elf64_load_segment segments[2] = {0};
    assert(elf64_visit_load_segments(image, sizeof(image), RAM_SIZE,
                                     record_segment, segments) == 0);
    assert(segments[0].guest_start == LOAD_ADDR && segments[0].file_offset == 512);
    assert(segments[0].file_size == 16 && segments[0].memory_size == 32);
    assert(segments[0].readable && segments[0].executable && !segments[0].writable);
    assert(segments[1].guest_start == LOAD_ADDR + 0x1000 && segments[1].file_offset == 0);
    assert(segments[1].file_size == 0 && segments[1].memory_size == 64);
    assert(segments[1].readable && segments[1].writable && !segments[1].executable);
}

static void test_file_metadata_snapshot(void) {
    fixture();
    Elf64_Ehdr h = header();
    Elf64_Phdr p = segment(0);
    h.e_phoff = 16384;
    set_header(h);
    FILE *file = tmpfile();
    assert(file);
    int fd = fileno(file);
    assert(pwrite(fd, image, sizeof(image), 0) == (ssize_t)sizeof(image));
    assert(pwrite(fd, &p, sizeof(p), (off_t)h.e_phoff) == (ssize_t)sizeof(p));
    assert(lseek(fd, 7, SEEK_SET) == 7);

    size_t image_size = (size_t)h.e_phoff + sizeof(p);
    struct elf64_image_info info;
    struct elf64_load_segment *map = NULL;
    assert(elf64_inspect_fd(fd, image_size, RAM_SIZE, &info, &map) == 0);
    assert(info.entry == LOAD_ADDR && info.load_segments == 1);
    assert(info.file_bytes == 16 && info.zero_bytes == 16);
    assert(map[0].header_index == 0 && map[0].guest_start == LOAD_ADDR);
    assert(map[0].file_offset == 512 && map[0].file_size == 16);
    assert(map[0].memory_size == 32 && map[0].executable);
    assert(lseek(fd, 0, SEEK_CUR) == 7);
    free(map);

    /* A file can shrink since its size was captured by the caller. */
    assert(ftruncate(fd, (off_t)image_size - 1) == 0);
    info.entry = UINT64_MAX;
    map = NULL;
    assert(elf64_inspect_fd(fd, image_size, RAM_SIZE, &info, &map) == -1);
    assert(info.entry == UINT64_MAX && map == NULL);
    assert(fclose(file) == 0);
    cases += 2;
}

static void test_nutshell_handoff(void) {
    uint32_t prefix[] = {0, 0, 0xe85250d6U, 0, 24, 0x17adaf12U, 0, 8};
    struct elf64_image_info info = {.entry = 0x100020, .load_segments = 1};
    struct elf64_load_segment segment = {.guest_start = LOAD_ADDR};
    struct nutshell_handoff handoff;
    const uint32_t golden[] = {
        0x100020, 0x36d76289, 0x70010, 0x2,
        80, 0, 6, 64, 24, 0,
        0, 0, 0x100000, 0, 2, 0,
        0x100000, 0, 0xf00000, 0, 1, 0,
        0, 8,
    };
    assert(nutshell_build_handoff((const unsigned char *)prefix, sizeof(prefix),
                                   RAM_SIZE, &info, &segment, &handoff));
    assert(sizeof(handoff) == sizeof(golden));
    assert(memcmp(&handoff, golden, sizeof(handoff)) == 0);

    segment.guest_start = LOAD_ADDR - 1;
    assert(!nutshell_build_handoff((const unsigned char *)prefix, sizeof(prefix),
                                    RAM_SIZE, &info, &segment, &handoff));
    segment.guest_start = LOAD_ADDR;
    prefix[5] = 0;
    assert(!nutshell_build_handoff((const unsigned char *)prefix, sizeof(prefix),
                                    RAM_SIZE, &info, &segment, &handoff));
    assert(memcmp(&handoff, golden, sizeof(handoff)) == 0);
    cases += 3;
}

static void test_headers(void) {
    fixture(); reject(0);
    fixture(); reject(sizeof(Elf64_Ehdr) - 1);
    fixture(); image[0] = 0; reject(sizeof(image));
    fixture(); image[EI_CLASS] = ELFCLASS32; reject(sizeof(image));
    fixture(); image[EI_DATA] = ELFDATA2MSB; reject(sizeof(image));
    fixture(); image[EI_VERSION] = 0; reject(sizeof(image));
#define BAD_HEADER(field, value) do { \
    fixture(); Elf64_Ehdr h = header(); h.field = (value); \
    set_header(h); reject(sizeof(image)); \
} while (0)
    BAD_HEADER(e_machine, EM_AARCH64);
    BAD_HEADER(e_type, ET_DYN);
    BAD_HEADER(e_version, 0);
    BAD_HEADER(e_ehsize, 0);
    BAD_HEADER(e_phentsize, 0);
    BAD_HEADER(e_phnum, 0);
    BAD_HEADER(e_phnum, 1025);
    BAD_HEADER(e_phoff, UINT64_MAX);
    BAD_HEADER(e_phoff, IMAGE_SIZE - sizeof(Elf64_Phdr) + 1);
    BAD_HEADER(e_entry, LOAD_ADDR + 16); /* BSS is not entry code. */
    BAD_HEADER(e_entry, UINT64_MAX);
#undef BAD_HEADER
}

static void test_segments(void) {
#define BAD_SEGMENT(field, value) do { \
    fixture(); Elf64_Phdr p = segment(0); p.field = (value); \
    set_segment(0, p); reject(sizeof(image)); \
} while (0)
    BAD_SEGMENT(p_type, PT_NOTE);
    BAD_SEGMENT(p_type, PT_INTERP);
    BAD_SEGMENT(p_type, PT_DYNAMIC);
    BAD_SEGMENT(p_flags, PF_R);
    BAD_SEGMENT(p_memsz, 15);
    BAD_SEGMENT(p_offset, UINT64_MAX);
    BAD_SEGMENT(p_offset, IMAGE_SIZE - 15);
    BAD_SEGMENT(p_memsz, UINT64_MAX);
    BAD_SEGMENT(p_vaddr, LOAD_ADDR + 1);
    BAD_SEGMENT(p_align, 3);
    BAD_SEGMENT(p_align, 4096); /* offset is not congruent with vaddr. */
#undef BAD_SEGMENT
    const uint64_t bad_addresses[] = {
        UINT64_MAX, RAM_SIZE, VM_PAGE_TABLE_PML4 - 1,
        VM_PAGE_TABLE_PML4, VM_BOOT_TABLES_END - 1,
        VM_LONG_MODE_STACK - VM_STACK_SIZE - 1,
        VM_LONG_MODE_STACK - 1,
    };
    for (size_t i = 0; i < sizeof(bad_addresses) / sizeof(bad_addresses[0]); i++) {
        fixture();
        Elf64_Phdr p = segment(0);
        p.p_vaddr = p.p_paddr = bad_addresses[i];
        set_segment(0, p);
        Elf64_Ehdr h = header(); h.e_entry = bad_addresses[i]; set_header(h);
        reject(sizeof(image));
    }
    /* Adjacent ranges, exact file end, legal zero/one alignment and a
     * non-aligned but congruent address/offset must remain accepted. */
    const uint64_t good_addresses[] = {
        VM_PAGE_TABLE_PML4 - 32, VM_BOOT_TABLES_END,
        VM_LONG_MODE_STACK - VM_STACK_SIZE - 32,
        VM_LONG_MODE_STACK, RAM_SIZE - 32,
    };
    for (size_t i = 0; i < sizeof(good_addresses) / sizeof(good_addresses[0]); i++) {
        fixture();
        Elf64_Phdr p = segment(0);
        p.p_vaddr = p.p_paddr = good_addresses[i];
        p.p_align = 0;
        p.p_offset = IMAGE_SIZE - p.p_filesz;
        set_segment(0, p);
        Elf64_Ehdr h = header(); h.e_entry = p.p_paddr; set_header(h);
        accept();
    }
    fixture();
    Elf64_Phdr p = segment(0);
    p.p_vaddr = p.p_paddr = LOAD_ADDR + 512; p.p_align = 4096;
    set_segment(0, p);
    Elf64_Ehdr h = header(); h.e_entry = p.p_paddr; set_header(h);
    accept();
}

static void test_multiple_segments(void) {
    fixture();
    Elf64_Ehdr h = header(); h.e_phnum = 2; set_header(h);
    Elf64_Phdr p = segment(0);
    p.p_paddr = p.p_vaddr = LOAD_ADDR + 31; /* First segment's BSS tail. */
    set_segment(1, p);
    reject(sizeof(image));
    p.p_paddr = p.p_vaddr = LOAD_ADDR - 32; /* Disjoint but out of order. */
    set_segment(1, p);
    reject(sizeof(image));
    p.p_paddr = p.p_vaddr = LOAD_ADDR + 32;
    set_segment(1, p);
    accept();
    expect_load_info(2, 32, 32);
    p.p_memsz = p.p_filesz = 0;
    p.p_paddr = p.p_vaddr = VM_PAGE_TABLE_PML4; /* Empty: no reservation hit. */
    set_segment(1, p);
    accept();
    expect_load_info(1, 16, 16);
    p.p_type = PT_NOTE;
    set_segment(1, p);
    accept();
    p.p_type = PT_INTERP;
    set_segment(1, p);
    reject(sizeof(image));
}

int main(void) {
    ram = malloc(RAM_SIZE);
    assert(ram);
    fixture(); accept();
    assert(ram[LOAD_ADDR - 1] == 0xA5);
    for (unsigned int i = 0; i < 16; i++) assert(ram[LOAD_ADDR + i] == 0xCC);
    for (unsigned int i = 16; i < 32; i++) assert(ram[LOAD_ADDR + i] == 0);
    assert(ram[LOAD_ADDR + 32] == 0xA5);
    test_headers();
    test_segments();
    test_multiple_segments();
    test_load_map();
    test_file_metadata_snapshot();
    test_nutshell_handoff();
    /* Headers may start at an unaligned host address. */
    fixture();
    unsigned char unaligned[IMAGE_SIZE + 1];
    memcpy(unaligned + 1, image, IMAGE_SIZE);
    uint64_t entry = 0;
    assert(elf64_validate(unaligned + 1, IMAGE_SIZE, RAM_SIZE, &entry) == 0);
    assert(elf64_validate(NULL, IMAGE_SIZE, RAM_SIZE, &entry) == -1);
    assert(elf64_validate(image, IMAGE_SIZE, RAM_SIZE, NULL) == -1);
    struct vm invalid_vm = { .mem = MAP_FAILED, .mem_size = RAM_SIZE };
    assert(elf64_load(&invalid_vm, image, IMAGE_SIZE, &entry) == -1);
    assert(elf64_load(NULL, image, IMAGE_SIZE, &entry) == -1);
    free(ram);
    printf("[ok] loader: %u fixtures, atomic rejection, BSS and unaligned headers\n", cases);
    return 0;
}
