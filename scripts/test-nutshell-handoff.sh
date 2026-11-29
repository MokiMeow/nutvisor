#!/usr/bin/env bash
set -euo pipefail

vmm=$1
kernel=$2
trampoline=$3
build=$4
ram_mib=${NUTSHELL_RAM_MIB:-16}
qemu=${QEMU:-qemu-system-x86_64}
timeout_seconds=${NUTSHELL_HANDOFF_TIMEOUT:-60}

if [[ ! -f $kernel ]]; then
    printf 'Nutshell kernel must be a regular file: %s\n' "$kernel" >&2
    exit 1
fi
mkdir -p -- "$build"
run=$(mktemp -d -- "$build/nutshell-handoff.XXXXXX")
snapshot=$run/kernel.bin
sector=$run/nutshell-trampoline.bin
handoff=$run/nutshell-handoff.bin
disk=$run/nutshell-handoff-disk.img
serial=$run/nutshell-handoff-serial.log
monitor=$run/nutshell-handoff-qemu.log

# The exporter and emulator must read the same ELF even across a rebuild.
# Read at most one byte past the VMM cap so its size check can reject it.
if ! dd if="$kernel" of="$snapshot" bs=64K count=134217729 \
        iflag=count_bytes,fullblock,nonblock status=none ||
        ! "$vmm" --export-nutshell-handoff --ram-mib "$ram_mib" "$snapshot" >"$handoff"; then
    rm -f -- "$snapshot" "$handoff"
    rmdir -- "$run"
    exit 1
fi
head -c 513 -- "$trampoline" >"$sector"
if [[ $(wc -c <"$sector") -ne 512 || $(wc -c <"$handoff") -ne 96 ]]; then
    printf 'Unexpected Nutshell boot sector or handoff record size\n' >&2
    exit 1
fi
cat -- "$sector" "$handoff" >"$disk"
truncate -s 1024 "$disk"
: >"$serial"
printf 'Nutshell handoff artifacts in %s\n' "$run"
status=0
timeout --kill-after=5s "$timeout_seconds" "$qemu" \
    -accel tcg -m "$ram_mib" -nic none -display none -monitor none \
    -boot order=c -drive "file=$disk,format=raw,if=ide,snapshot=on" \
    -device "loader,file=$snapshot" \
    -serial "file:$serial" -no-reboot \
    -device isa-debug-exit,iobase=0xf4,iosize=0x04 >"$monitor" 2>&1 || status=$?

cat -- "$serial"
if [[ $status -ne 1 ]]; then
    cat -- "$monitor" >&2
    printf 'Nutshell handoff self-test returned QEMU status %s\n' "$status" >&2
    exit 1
fi
for marker in '[ok] test-boot-df' '[ok] test-pmm-map' '[ok] timer-tick' \
    '[ok] test-pmm' '[ok] test-heap' 'scripted-shell-ok' '[ok] test-shell' '[ok] kernel-selftest'; do
    grep -Fq -- "$marker" "$serial" || {
        cat -- "$monitor" >&2
        printf 'Missing Nutshell handoff serial marker %s\n' "$marker" >&2
        exit 1
    }
done
(
    cd -- "$run"
    sha256sum kernel.bin nutshell-trampoline.bin nutshell-handoff.bin \
        nutshell-handoff-disk.img nutshell-handoff-serial.log
) >"$run/SHA256SUMS"
printf '[ok] Nutshell handoff self-test\n'
