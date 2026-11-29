# nutvisor — build system
#
# Quick start (WSL2 / Linux with nested virtualization):
#   ./scripts/setup-kvm.sh    # ensure /dev/kvm is available (one time per boot)
#   make run                  # build the VMM + guests and run the current guest

CC     := gcc
NASM   := nasm
LD     := ld
# gnu11 (not c11) so POSIX/Linux symbols like O_CLOEXEC and MAP_ANONYMOUS from
# <fcntl.h>/<sys/mman.h> are visible without hand-rolling feature-test macros.
CFLAGS := -std=gnu11 -Wall -Wextra -Iinclude -O2
BUILD  := build
QEMU   ?= qemu-system-x86_64
NUTSHELL_KERNEL ?= ../nutshell/build/test/kernel.bin

VMM_SRC := $(wildcard src/*.c)
VMM_OBJ := $(patsubst src/%.c,$(BUILD)/%.o,$(VMM_SRC))
VMM     := $(BUILD)/nutvisor
HEADERS := $(wildcard include/*.h)
UNIT_TESTS := $(BUILD)/test-loader $(BUILD)/test-vm $(BUILD)/test-devices
SANITIZER_FLAGS := -std=gnu11 -Wall -Wextra -Werror -Iinclude -O1 -g \
    -fsanitize=address,undefined -fno-omit-frame-pointer

GUEST_SRC := guests/hello16.asm
GUEST_BIN := $(BUILD)/hello16.bin
SERIAL_GUEST_SRC := guests/serial-driver.asm
SERIAL_GUEST_BIN := $(BUILD)/serial-driver.bin
LONG_GUEST_SRC := guests/hello64.asm
LONG_GUEST_BIN := $(BUILD)/hello64.bin
MMIO_GUEST_SRC := guests/mmio-demo.asm
MMIO_GUEST_BIN := $(BUILD)/mmio-demo.bin
FAULT_GUEST_SRC := guests/fault64.asm
FAULT_GUEST_BIN := $(BUILD)/fault64.bin
KERNEL_SRC := guests/kernel/entry.asm
KERNEL_OBJ := $(BUILD)/kernel-entry.o
ifeq ($(BUILD),build)
KERNEL_ELF := guests/kernel/kernel.elf
else
KERNEL_ELF := $(BUILD)/kernel.elf
endif

.PHONY: all test test-host test-unit test-cli test-nutshell-handoff sanitize run run-fault run-mmio run-long run-serial run-hello16 check-kvm clean

all: $(VMM) $(GUEST_BIN) $(SERIAL_GUEST_BIN) $(LONG_GUEST_BIN) $(MMIO_GUEST_BIN) $(FAULT_GUEST_BIN) $(KERNEL_ELF)

test: test-host
	$(MAKE) check-kvm
	VMM="$(abspath $(VMM))" BUILD_DIR="$(BUILD)" KERNEL_ELF="$(KERNEL_ELF)" ./scripts/self-test.sh

test-unit: $(UNIT_TESTS)
	$(BUILD)/test-loader
	$(BUILD)/test-vm
	$(BUILD)/test-devices

test-cli: all
	VMM="$(abspath $(VMM))" BUILD_DIR="$(BUILD)" KERNEL_ELF="$(KERNEL_ELF)" ./scripts/host-test.sh

test-host: test-unit test-cli

$(BUILD)/nutshell-trampoline.bin: tests/nutshell-trampoline.asm | $(BUILD)
	$(NASM) -f bin $< -o $@

test-nutshell-handoff: $(VMM) $(BUILD)/nutshell-trampoline.bin
	QEMU="$(QEMU)" bash scripts/test-nutshell-handoff.sh "$(VMM)" \
		"$(NUTSHELL_KERNEL)" "$(BUILD)/nutshell-trampoline.bin" "$(BUILD)"

sanitize:
	$(MAKE) BUILD=build/sanitize CFLAGS="$(SANITIZER_FLAGS)" test-host

$(BUILD)/test-loader: tests/test_loader.c src/loader.c src/nutshell_handoff.c $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) -UNDEBUG $(LDFLAGS) -o $@ tests/test_loader.c src/loader.c src/nutshell_handoff.c

$(BUILD)/test-devices: tests/test_devices.c src/ioport.c src/serial.c src/mmio.c $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) -UNDEBUG $(LDFLAGS) -o $@ tests/test_devices.c src/ioport.c src/serial.c src/mmio.c

$(BUILD)/test-vm: tests/test_vm.c src/vm.c $(HEADERS) | $(BUILD)
	$(CC) $(CFLAGS) -UNDEBUG $(LDFLAGS) -o $@ tests/test_vm.c src/vm.c

$(BUILD):
	mkdir -p $(BUILD)

$(BUILD)/%.o: src/%.c | $(BUILD)
	$(CC) $(CFLAGS) -MMD -MP -c $< -o $@

$(VMM): $(VMM_OBJ)
	$(CC) $(CFLAGS) $(LDFLAGS) -o $@ $(VMM_OBJ)

$(GUEST_BIN): $(GUEST_SRC) | $(BUILD)
	$(NASM) -f bin $< -o $@

$(SERIAL_GUEST_BIN): $(SERIAL_GUEST_SRC) | $(BUILD)
	$(NASM) -f bin $< -o $@

$(LONG_GUEST_BIN): $(LONG_GUEST_SRC) | $(BUILD)
	$(NASM) -f bin $< -o $@

$(MMIO_GUEST_BIN): $(MMIO_GUEST_SRC) | $(BUILD)
	$(NASM) -f bin $< -o $@

$(FAULT_GUEST_BIN): $(FAULT_GUEST_SRC) | $(BUILD)
	$(NASM) -f bin $< -o $@

$(KERNEL_OBJ): $(KERNEL_SRC) | $(BUILD)
	$(NASM) -f elf64 $< -o $@

$(KERNEL_ELF): $(KERNEL_OBJ) guests/kernel/linker.ld
	$(LD) -nostdlib -z max-page-size=0x1000 -T guests/kernel/linker.ld \
		-o $@ $(KERNEL_OBJ)

# Load the KVM module if the device node is missing (needed after a WSL
# restart). Note the device *existing* says nothing about whether this user can
# open it, so check read/write access too — that distinction is what made the
# guest fail on CI runners, which ship a root-only /dev/kvm.
check-kvm:
	@if [ ! -e /dev/kvm ]; then \
	  echo ">> /dev/kvm missing; loading kvm_intel..."; \
	  modprobe kvm_intel 2>/dev/null || sudo modprobe kvm_intel 2>/dev/null || true; \
	fi
	@test -e /dev/kvm || { \
	  echo "ERROR: /dev/kvm does not exist. Run ./scripts/setup-kvm.sh"; \
	  echo "       (see docs/01-getting-started.md for nested-virt requirements)."; \
	  exit 1; }
	@{ test -r /dev/kvm && test -w /dev/kvm; } || { \
	  echo "ERROR: /dev/kvm exists but this user cannot open it."; \
	  echo "       Fix: sudo usermod -aG kvm $$USER   (then start a new shell),"; \
	  echo "       or run as root. Current permissions:"; \
	  ls -l /dev/kvm; \
	  exit 1; }

run: check-kvm $(VMM) $(KERNEL_ELF)
	$(VMM) $(KERNEL_ELF)

run-fault: check-kvm $(VMM) $(FAULT_GUEST_BIN)
	$(VMM) --long $(FAULT_GUEST_BIN)

run-mmio: check-kvm $(VMM) $(MMIO_GUEST_BIN)
	$(VMM) --long $(MMIO_GUEST_BIN)

run-long: check-kvm $(VMM) $(LONG_GUEST_BIN)
	$(VMM) --long $(LONG_GUEST_BIN)

run-serial: check-kvm $(VMM) $(SERIAL_GUEST_BIN)
	$(VMM) --real $(SERIAL_GUEST_BIN)

run-hello16: check-kvm $(VMM) $(GUEST_BIN)
	$(VMM) --real $(GUEST_BIN)

clean:
	rm -rf $(BUILD) $(KERNEL_ELF)

-include $(VMM_OBJ:.o=.d)
