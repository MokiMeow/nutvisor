# 05: Guest memory

*Introduced in milestone 0; deepened in milestones 2 and 4.*

## The core idea

The guest's physical RAM is just host memory you `mmap` and hand to KVM:

```c
uint8_t *mem = mmap(NULL, size, PROT_READ|PROT_WRITE,
                    MAP_SHARED|MAP_ANONYMOUS, -1, 0);
struct kvm_userspace_memory_region region = {
    .slot = 0,
    .guest_phys_addr = 0,          // where it appears in the guest
    .memory_size = size,
    .userspace_addr = (uint64_t)mem // where it lives in the host
};
ioctl(vm_fd, KVM_SET_USER_MEMORY_REGION, &region);
```

After this, **guest-physical address `P` is `mem + P`** on the host. Loading a
guest is a `memcpy` into `mem` at the right offset; inspecting guest memory
after a run is a read from `mem`.

## Memory slots

A VM has several numbered *slots*, each mapping a host range to a guest-physical
range. v1 uses one slot for all of low RAM. You'd add slots for:
- a separate region for a loaded kernel at a high address,
- read-only regions (`KVM_MEM_READONLY`) to trap writes,
- holes that deliberately aren't backed, so accesses become `KVM_EXIT_MMIO`
  (that's how MMIO devices work: see [docs/07](07-device-emulation.md)).

## Layout as the guest grows

| Milestone | Guest layout |
|-----------|--------------|
| M0 | 1 MiB flat; guest blob at `0x1000`, real mode |
| M2 | 64 MiB RAM; flat guest at `0x100000`; paging at `0x2000`–`0x4fff`, GDT at `0x5000`, stack reserved at `0x7f0000`–`0x7fffff`, initial RSP `0x800000` |
| M4 | ELF `PT_LOAD` segments copied to validated `p_paddr` ranges; zero-filled `.bss`; entry at executable `e_entry` |

## Gotchas

- **Bounds-check every load.** `guest_addr + len` must fit in `mem_size`
  (nutvisor's `vm_load_guest` does this): a guest image that overruns silently
  corrupts adjacent guest memory.
- **Alignment.** Page tables and some structures the guest expects must be
  page-aligned in guest-physical space; choose load addresses accordingly.
- **MMIO holes.** The control device at `0x10000000` is within the low-GiB
  identity map but outside the 64 MiB RAM slot. Accesses therefore reach KVM
  translation successfully and exit to the VMM as `KVM_EXIT_MMIO`.
- **Identity vs. higher-half.** The implemented PML4 at `0x2000`, PDPT at
  `0x3000`, and page directory at `0x4000` identity-map the first GiB with
  2 MiB pages. The GDT lives at `0x5000`.

## Bootstrap reservations

`include/memory_layout.h` is the shared source of bootstrap addresses used by
both loading and vCPU setup. ELF and `--long` images must avoid the page-table/GDT
range `[0x2000, 0x6000)` and the downward-growing stack `[0x7f0000, 0x800000)`.
These reservations prevent setup from erasing loaded code/data and initial stack
writes from corrupting an otherwise valid ELF. They do not apply to `--real`
blobs, which do not use the long-mode bootstrap. The loader does not prevent a
running guest from deliberately modifying its own page tables or stack.

### Size a guest before boot

Run `build/nutvisor --check-map guests/kernel/kernel.elf`. The
`minimum_ram_mib` value is the smallest whole MiB setting that fits the
image and bootstrap layout. It accounts for holes between segments, zero
fill and the long-mode stack reservation. `trailing_bytes` counts bytes
above the required range at the selected RAM size. Leave room for guest
allocations. These values describe the load layout only.

### Explore a load map offline

Save [memory-map.html](assets/memory-map.html) as a file and open it in a
modern browser with JavaScript enabled. Choose **Open JSON** and select a
version 1 load report of up to 1 MiB. The viewer reads the report locally.
It has no remote resources and does not open guest binaries.

```sh
make all
build/nutvisor --check-json guests/kernel/kernel.elf > build/map.json
build/nutvisor --check-map guests/kernel/kernel.elf
```

Select a range, then **Zoom to range** to separate its file bytes and
zero fill. Enter a decimal or hexadecimal address and choose **Locate**.
The first byte after a range belongs to the next range or a gap. The viewer
widens small bands to keep them visible. Read the numeric bounds for exact
addresses. A gap describes the initial load layout only.

For a segment with both file data and zero fill, use **Last file byte**
and **First zero byte** to inspect the transition. The buttons show guest
addresses. Only the first has a corresponding offset in the image.
The buttons disappear for gaps, reserved memory and segments containing
only one kind of data.

The four bundled reports were captured from the example kernel, the flat
16-bit and 64-bit guests, and the sibling Nutshell test kernel. The last
comes from [Nutshell 8b618b2](https://github.com/MokiMeow/nutshell/commit/8b618b2e2afc05fc369feedc8ea5a6c1261b7211)
and uses `--elf ../nutshell/build/test/kernel.bin` since its extension is
`.bin`. Local builds can differ. Try `0x800000` in a long-mode example.
One mapped page above the stack pointer explains the 9 MiB minimum even
when all segments fit below 8 MiB. The viewer checks basic consistency.
The loader remains authoritative for image validation.

After `make all`, optionally run `node --test tests/memory-map.test.mjs`
with Node 20 or newer to compare viewer sizing against CLI output and
check the sample boundaries. The VMM build and the viewer need no Node runtime.

To check the bundled Nutshell example against a particular test kernel,
supply the path explicitly. This compares the entire load report, including
the size of the ELF, which can also change with the toolchain.

```sh
make -C ../nutshell build/test/kernel.bin
NUTSHELL_KERNEL=../nutshell/build/test/kernel.bin node --test tests/memory-map.test.mjs
```

When updating the example, use the output of
`build/nutvisor --check-json --elf ../nutshell/build/test/kernel.bin` for the
last report in the viewer's `samples` block and update the source revision.
