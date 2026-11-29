#!/usr/bin/env bash
set -euo pipefail

vmm=$1
kernel=$2
trampoline=$3
build=$4
ram_mib=${NUTSHELL_RAM_MIB:-16}
qemu=${QEMU:-qemu-system-x86_64}
timeout_seconds=${NUTSHELL_HANDOFF_TIMEOUT:-60}

mkdir -p -- "$build"
handoff=$build/nutshell-handoff.bin
disk=$build/nutshell-handoff-disk.img
serial=$build/nutshell-handoff-serial.log
monitor=$build/nutshell-handoff-qemu.log
"$vmm" --export-nutshell-handoff --ram-mib "$ram_mib" "$kernel" >"$handoff"
cat -- "$trampoline" "$handoff" >"$disk"
truncate -s 1024 "$disk"
: >"$serial"
status=0
timeout --kill-after=5s "$timeout_seconds" "$qemu" \
    -accel tcg -m "$ram_mib" -nic none -display none -monitor none \
    -boot order=c -drive "file=$disk,format=raw,if=ide,snapshot=on" \
    -device "loader,file=$kernel" \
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
printf '[ok] Nutshell handoff self-test\n'
