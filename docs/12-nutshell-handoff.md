# Boot a Nutshell handoff in QEMU

Nutvisor can validate the sibling Nutshell kernel ELF and export its initial
Multiboot2 register and memory state. The integration test uses this output
to boot the actual Nutshell test kernel under QEMU TCG. It runs without a
GRUB ISO or a KVM device.

Run these commands from Nutvisor with the `nutshell` and `nutvisor`
checkouts side by side.

```sh
make -C ../nutshell build/test/kernel.bin
make test-nutshell-handoff
```

Use an x86-64 Linux host with GNU Make, GCC, GNU binutils, NASM, Bash, GNU
Coreutils, and `qemu-system-x86_64`. On Ubuntu, install `make`, `gcc`,
`binutils`, `nasm`, and `qemu-system-x86` in addition to the base userland.
Set `NUTSHELL_KERNEL` on the Make
command line to choose a different Nutshell test ELF. Set `NUTSHELL_RAM_MIB`
to use a RAM budget from 9 to 64 MiB. The default is 16 MiB.
Quote the checkout path and the whole path override when a sibling directory
has spaces. Keep the relative Make `BUILD` value free of whitespace.

```sh
make -C '../Nutshell checkout' build/test/kernel.bin
make test-nutshell-handoff 'NUTSHELL_KERNEL=../Nutshell checkout/build/test/kernel.bin'
```

The command prints its artifact directory under `build/`. Its serial log
contains `[ok] timer-tick`, `scripted-shell-ok`, and `[ok] kernel-selftest`
when the kernel self-test succeeds. The test requires the debug-port exit
as well as those serial results. `SHA256SUMS` binds that run's `kernel.bin`,
`nutshell-trampoline.bin`, `nutshell-handoff.bin`,
`nutshell-handoff-disk.img`, and `nutshell-handoff-serial.log`.
From Nutvisor, verify the receipt using the printed directory name.

```sh
cd 'build/nutshell-handoff.REPLACE_WITH_RUN_SUFFIX'
sha256sum -c SHA256SUMS
```

The Nutvisor `ci` workflow checks the host suite and conditionally runs its
regular KVM tests. Run the sibling handoff locally with the commands above.

Build `build/nutvisor` and run the export directly to save only the handoff.

```sh
make build/nutvisor
build/nutvisor --export-nutshell-handoff --ram-mib 16 \
    ../nutshell/build/test/kernel.bin > build/nutshell-handoff.bin
```

The export applies the usual identity-mapped ELF and RAM checks, with a
128 MiB input-file cap. It expects the minimal i386 Multiboot2 header used
by Nutshell and load segments at or above 1 MiB. A valid export is 96 bytes.

| Offset | Contents |
|---|---|
| 0 | 32-bit physical entry address from the ELF |
| 4 | `EAX`, Multiboot2 boot magic `0x36d76289` |
| 8 | `EBX`, aligned boot-info address `0x70010` |
| 12 | Initial `EFLAGS`, `0x2` with maskable interrupts disabled |
| 16 | 80-byte Multiboot2 boot info with memory map and end tag |

All fields are little-endian. Place the record at guest address `0x70000`.
Its memory map reserves the first MiB for the BIOS area and boot data, with
the rest available up to the selected RAM size. The kernel reserves its own
image during physical memory initialization.

The exporter and QEMU consume the same run-local snapshot of the ELF. QEMU
loads its segments independently. The test boot sector reads the
export from the next disk sector into the specified address after BIOS
initialization. It enables A20, establishes flat 32-bit protected mode with
paging disabled, and consumes the preamble before jumping to the ELF entry.
Nutshell then enables long mode and initializes memory, serial,
and its interrupt handlers. QEMU supplies the emulated PIC and PIT for the
timer check. The regular Nutvisor KVM path still boots its existing guest
formats. Running Nutshell through that path requires KVM device and interrupt
integration and hardware verification. Bring-up needs an IRQ0 timer, a
handler for the port `0x80` delay writes, and the `0xf4` self-test exit.
Interactive input adds a keyboard device and IRQ1 delivery.

- [GNU Multiboot2 specification](https://www.gnu.org/software/grub/manual/multiboot2/multiboot.html)
- [QEMU generic loader](https://www.qemu.org/docs/master/system/generic-loader.html)
- [Linux KVM device and interrupt API](https://docs.kernel.org/virt/kvm/api.html)
- [Nutvisor guest strategy ADR](decisions/0003-guest-strategy.md)
