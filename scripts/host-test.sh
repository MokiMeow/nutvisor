#!/usr/bin/env bash
# CLI/preflight regression tests: no working KVM device is needed.
set -euo pipefail
repo_dir=$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")/.." && pwd)
cd "$repo_dir"
vmm=${VMM:-./build/nutvisor}
build_dir=${BUILD_DIR:-build}
kernel_elf=${KERNEL_ELF:-guests/kernel/kernel.elf}
test_dir=$(mktemp -d)
trap 'rm -rf -- "$test_dir"' EXIT

expect() {
    local expected=$1 marker=$2 status=0
    shift 2
    "$@" >"$test_dir/output" 2>&1 || status=$?
    if [[ "$status" != "$expected" ]] || ! grep -Fq -- "$marker" "$test_dir/output"; then
        printf '[FAIL] expected status=%s marker=%s; got status=%s\n' \
            "$expected" "$marker" "$status" >&2
        cat "$test_dir/output" >&2
        exit 1
    fi
}

expect 0 'usage:' "$vmm" --help
expect 2 'usage:' "$vmm" --unknown
expect 2 'usage:' "$vmm" --long
expect 2 'usage:' "$vmm" --real --elf README.md
expect 2 'usage:' "$vmm" --check --check README.md
expect 2 'usage:' "$vmm" --probe-kvm README.md
expect 2 'usage:' "$vmm" --check --probe-kvm
expect 2 'usage:' "$vmm" --check --check-map README.md
expect 2 'usage:' "$vmm" --check-map --check-json README.md
expect 2 'usage:' "$vmm" --ram-mib
expect 2 'requires an integer from 1 to 64' "$vmm" --ram-mib 0
expect 2 'requires an integer from 1 to 64' "$vmm" --ram-mib 65
expect 2 'requires an integer from 1 to 64' "$vmm" --ram-mib 1MiB
expect 2 'usage:' "$vmm" --ram-mib 16 --ram-mib 32
expect 0 'image valid, entry=0x100000' "$vmm" --check "$kernel_elf"
expect 0 'image valid, entry=0x100000' "$vmm" --elf --check "$kernel_elf"
expect 0 'format=elf64 mode=long64' "$vmm" --check "$kernel_elf"
expect 0 'load_segments=' "$vmm" --check "$kernel_elf"
expect 0 'LOAD[0] guest=[0x100000,' "$vmm" --check-map "$kernel_elf"
expect 0 'LOAD[1] guest=[0x101000,' "$vmm" --check-map "$kernel_elf"
expect 0 'RESERVED bootstrap-tables guest=[0x2000,0x6000)' "$vmm" --check-map "$kernel_elf"
printf '\x90\x90\xf4' >"$test_dir/tiny"
expect 0 'LOAD[0] guest=[0x1000,0x1003) file=[0x0,0x3) zero_bytes=0' \
    "$vmm" --check-map --real "$test_dir/tiny"
expect 0 'LOAD[0] guest=[0x100000,0x100003) file=[0x0,0x3) zero_bytes=0' \
    "$vmm" --check-map --long "$test_dir/tiny"
expect 0 'RESERVED bootstrap-stack guest=[0x7f0000,0x800000)' \
    "$vmm" --check-map --long "$test_dir/tiny"
expect 0 "minimum_ram_mib=1 trailing_bytes=1044477" "$vmm" --check-map --ram-mib 1 --real "$test_dir/tiny"
expect 0 "minimum_ram_mib=9 trailing_bytes=1044480" "$vmm" --check-map --ram-mib 9 --long "$test_dir/tiny"
expect 0 "minimum_ram_mib=9 " "$vmm" --check-map "$kernel_elf"
truncate -s 1044481 "$test_dir/boundary"
expect 0 "minimum_ram_mib=2 " "$vmm" --check-map --real "$test_dir/boundary"
expected_json='{"schema_version":1,"format":"flat","mode":"real16","entry":4096,"image_bytes":3,"guest_ram_bytes":1048576,"segments":[{"header_index":0,"guest_start":4096,"guest_end":4099,"file_start":0,"file_end":3,"zero_bytes":0,"elf_flags":null}],"reserved":[]}'
expect 0 "$expected_json" "$vmm" --check-json --ram-mib 1 --real "$test_dir/tiny"
grep -Fxq -- "$expected_json" "$test_dir/output"
expect 0 '"header_index":1,"guest_start":1052672' "$vmm" --check-json "$kernel_elf"
grep -Fq -- '"zero_bytes":8,"elf_flags":"rw-"' "$test_dir/output"
grep -Fq -- '"name":"bootstrap-tables","guest_start":8192,"guest_end":24576' "$test_dir/output"
if "$vmm" --check-json --elf README.md >"$test_dir/json" 2>"$test_dir/error"; then
    echo '[FAIL] JSON inspection accepted a non-ELF file' >&2
    exit 1
fi
test ! -s "$test_dir/json"
grep -Fq -- 'ELF: invalid magic' "$test_dir/error"
if [[ -c /dev/full ]]; then
    for mode in --check --check-map --check-json; do
        status=0
        "$vmm" "$mode" "$kernel_elf" >/dev/full 2>"$test_dir/error" || status=$?
        if [[ "$status" != 1 ]]; then
            printf '[FAIL] %s returned %s when its output could not be written\n' \
                "$mode" "$status" >&2
            exit 1
        fi
        grep -Fxq -- 'nutvisor: could not write inspection output' "$test_dir/error"
    done
fi
expect 1 'long mode requires at least 8392704 bytes' \
    "$vmm" --ram-mib 8 --check --long "$test_dir/tiny"
expect 0 'guest_ram_bytes=9437184' "$vmm" --check-map --ram-mib 9 "$kernel_elf"
truncate -s $((1048576 - 0x1000)) "$test_dir/ram-boundary"
expect 0 'guest_ram_bytes=1048576' "$vmm" --ram-mib 1 --check --real "$test_dir/ram-boundary"
truncate -s $((1048576 - 0x1000 + 1)) "$test_dir/ram-boundary"
expect 1 'image exceeds RAM' "$vmm" --ram-mib 1 --check --real "$test_dir/ram-boundary"
expect 0 'image valid, entry=0x1000' "$vmm" --check --real "$build_dir/hello16.bin"
expect 0 'format=flat mode=real16' "$vmm" --check --real "$build_dir/hello16.bin"
expect 0 'image valid, entry=0x100000' "$vmm" --check --long "$build_dir/hello64.bin"
expect 0 'format=flat mode=long64' "$vmm" --check --long "$build_dir/hello64.bin"
expect 1 'ELF: invalid magic' "$vmm" --check --elf README.md
expect 2 'usage:' "$vmm" --export-nutshell-handoff
expect 1 'expected a Nutshell ELF' "$vmm" --export-nutshell-handoff "$kernel_elf"
# Invalid input must be rejected before /dev/kvm even in execution mode.
expect 1 'ELF: invalid magic' "$vmm" --elf README.md
expect 1 'ELF: file is smaller' "$vmm" --check --elf "$build_dir/fault64.bin"
: >"$test_dir/empty"
expect 1 'guest image is empty' "$vmm" --check "$test_dir/empty"
expect 1 'No such file' "$vmm" --check "$test_dir/missing"
mkfifo "$test_dir/pipe"
expect 1 'guest image must be a regular file' timeout 3s "$vmm" --check "$test_dir/pipe"
expect 1 'guest image must be a regular file' "$vmm" --check "$test_dir"
ln -s "$test_dir/tiny" "$test_dir/regular-link"
expect 0 'image valid' "$vmm" --check "$test_dir/regular-link"
# Sparse files prove the allocation cap without consuming 128 MiB of disk/RAM.
truncate -s 134217729 "$test_dir/oversized"
expect 1 '128 MiB file limit' "$vmm" --check --elf "$test_dir/oversized"
truncate -s $((0x7f0000 - 0x100000)) "$test_dir/flat"
expect 0 'image valid' "$vmm" --check --long "$test_dir/flat"
truncate -s $((0x7f0000 - 0x100000 + 1)) "$test_dir/flat"
expect 1 'overlaps bootstrap memory' "$vmm" --check --long "$test_dir/flat"
# Real-mode blobs do not use the long-mode bootstrap tables/stack.
expect 0 'image valid' "$vmm" --check --real "$test_dir/flat"
if [[ ! -e /dev/kvm ]]; then
    expect 1 'open /dev/kvm' "$vmm" --probe-kvm
fi
echo '[ok] host CLI: preflight, probe, limit and option checks'
