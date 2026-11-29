CC      ?= gcc
MINGW   ?= x86_64-w64-mingw32-gcc
PYTHON  ?= python3
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Isrc -Iinclude -I$(GEN)
LDFLAGS ?=

BUILD   := build
GEN     := $(BUILD)/gen
WINLIB  := $(BUILD)/lib/x86_64-windows

# ---- host: winbridge (loader + wbcore + temporary host kernel32)
HOST_SRCS := src/main.c src/loader/loader.c \
             src/wbcore/dispatch.c src/wbcore/object.c src/wbcore/sync.c \
             src/wbcore/thread.c src/wbcore/teb.c src/wbcore/file.c src/wbcore/memory.c \
             src/win32/exports.c src/win32/kernel32.c
HOST_ASMS := src/wbcore/gate.S src/wbcore/call_entry.S
HOST_OBJS := $(HOST_SRCS:%.c=$(BUILD)/host/%.o) $(HOST_ASMS:%.S=$(BUILD)/host/%.o)

# ---- generated from spec/ntsvc.spec
GEN_FILES := $(GEN)/ntsvc_impl.h $(GEN)/ntsvc_table.h $(GEN)/ntdll_stubs.S $(GEN)/ntdll.def $(GEN)/wbntapi.h

# ---- PE side
PE_CFLAGS := -O2 -g -Wall -Wextra -nostdlib -ffreestanding -fno-stack-check -fno-stack-protector \
             -Iinclude -I$(GEN)
NTDLL     := $(WINLIB)/ntdll.dll
NTDLL_LIB := $(BUILD)/lib/libntdll.a

TEST_EXES := $(BUILD)/tests/hello.exe $(BUILD)/tests/nt_basic.exe

.PHONY: all test clean
all: $(BUILD)/winbridge $(NTDLL) $(TEST_EXES)

# single generator run produces every file
$(GEN)/.stamp: spec/ntsvc.spec tools/gen_ntsvc.py
	$(PYTHON) tools/gen_ntsvc.py spec/ntsvc.spec $(GEN)
	@touch $@
$(GEN_FILES): $(GEN)/.stamp

$(BUILD)/winbridge: $(HOST_OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ -lpthread

$(BUILD)/host/%.o: %.c $(GEN)/.stamp
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD)/host/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) -c -o $@ $<

# ntdll.dll: generated service stubs + gate pointer; also emits the import library
$(BUILD)/pe/ntdll/%.o: dlls/ntdll/%.c $(GEN)/.stamp
	@mkdir -p $(dir $@)
	$(MINGW) $(PE_CFLAGS) -c -o $@ $<
$(BUILD)/pe/ntdll/stubs.o: $(GEN)/ntdll_stubs.S
	@mkdir -p $(dir $@)
	$(MINGW) -c -o $@ $<

$(NTDLL): $(BUILD)/pe/ntdll/ntdll.o $(BUILD)/pe/ntdll/stubs.o $(GEN)/ntdll.def
	@mkdir -p $(dir $@) $(BUILD)/lib
	$(MINGW) -shared -nostdlib -Wl,--entry=DllMainCRTStartup -Wl,--dynamicbase \
		-Wl,--out-implib,$(NTDLL_LIB) -o $@ $(filter %.o,$^) $(GEN)/ntdll.def
$(NTDLL_LIB): $(NTDLL)

# Windows test programs: no CRT, entry `start`
$(BUILD)/tests/hello.exe: tests/hello.c
	@mkdir -p $(dir $@)
	$(MINGW) -O2 -nostdlib -ffreestanding -fno-stack-check -fno-stack-protector \
		-Wl,-e,start -Wl,--dynamicbase -o $@ $< -lkernel32

$(BUILD)/tests/nt_basic.exe: tests/nt_basic.c $(NTDLL_LIB) $(GEN)/.stamp
	@mkdir -p $(dir $@)
	$(MINGW) $(PE_CFLAGS) -Wl,-e,start -Wl,--dynamicbase -o $@ $< $(NTDLL_LIB)

test: all
	@fail=0; for t in $(TEST_EXES); do \
		echo "== $$t"; ./$(BUILD)/winbridge $$t; rc=$$?; echo "exit=$$rc"; [ $$rc -eq 0 ] || fail=1; \
		echo "== $$t (relocated)"; WB_FORCE_RELOC=1 ./$(BUILD)/winbridge $$t >/dev/null; rc=$$?; echo "exit=$$rc"; [ $$rc -eq 0 ] || fail=1; \
	done; exit $$fail

clean:
	rm -rf $(BUILD)

-include $(HOST_OBJS:.o=.d)
