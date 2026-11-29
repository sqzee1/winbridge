CC      ?= gcc
MINGW   ?= x86_64-w64-mingw32-gcc
CFLAGS  ?= -O2 -g
CFLAGS  += -std=gnu11 -Wall -Wextra -Isrc
LDFLAGS ?=

BUILD := build
SRCS  := src/main.c src/loader.c src/nt/teb.c src/win32/exports.c src/win32/kernel32.c
ASMS  := src/arch/x86_64/call_entry.S
OBJS  := $(SRCS:%.c=$(BUILD)/%.o) $(ASMS:%.S=$(BUILD)/%.o)

TEST_EXES := $(BUILD)/tests/hello.exe

.PHONY: all test clean
all: $(BUILD)/winbridge $(TEST_EXES)

$(BUILD)/winbridge: $(OBJS)
	$(CC) $(LDFLAGS) -o $@ $^ -lpthread

$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CFLAGS) -MMD -MP -c -o $@ $<

$(BUILD)/%.o: %.S
	@mkdir -p $(dir $@)
	$(CC) -c -o $@ $<

# Windows test programs: no CRT, entry `start`, kernel32 only
$(BUILD)/tests/%.exe: tests/%.c
	@mkdir -p $(dir $@)
	$(MINGW) -O2 -nostdlib -ffreestanding -fno-stack-check -fno-stack-protector \
		-Wl,-e,start -Wl,--dynamicbase -o $@ $< -lkernel32

test: all
	@for t in $(TEST_EXES); do \
		echo "== $$t"; ./$(BUILD)/winbridge $$t; echo "exit=$$?"; \
		echo "== $$t (relocated)"; WB_FORCE_RELOC=1 ./$(BUILD)/winbridge $$t; echo "exit=$$?"; \
	done

clean:
	rm -rf $(BUILD)

-include $(OBJS:.o=.d)
