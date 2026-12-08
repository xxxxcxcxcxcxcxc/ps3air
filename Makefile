.DEFAULT_GOAL := ps3
.DELETE_ON_ERROR:

CC ?= cc
HOST_CFLAGS ?= -O2 -g -Wall -Wextra
PS3_CFLAGS ?= -O2 -Wall -Wextra
PS3_LDFLAGS ?=
PS3DEV ?= /opt/ps3dev
PS3DK ?= $(PS3DEV)/ps3dk
export PS3DEV PS3DK

BUILD := build
HOST := $(BUILD)/host
PS3 := $(BUILD)/ps3
INCLUDES := -Isrc -Ivendor/shairplay
RAOP := $(wildcard vendor/shairplay/*.c vendor/shairplay/crypto/*.c vendor/shairplay/alac/*.c)
COMMON := src/mdns.c src/player.c src/receiver.c
PS3_SOURCES := $(COMMON) $(RAOP) src/plugin_ps3.c src/audio_ps3.c
PS3_OBJECTS := $(PS3_SOURCES:%.c=$(PS3)/%.o)
HOST_TESTS := $(HOST)/test_mdns $(HOST)/test_player $(HOST)/test_receiver

PPU_BIN := $(PS3DEV)/ppu/bin
PPU_CC := $(PPU_BIN)/powerpc64-ps3-elf-gcc
PRX_GEN := $(PS3DEV)/bin/prx-gen
NID_GEN := $(PS3DEV)/bin/nidgen
MAKE_SPRX := $(PS3DEV)/bin/make_sprx
PRX_LIB := $(PS3DK)/ppu/lib
PS3_STUBS := $(patsubst scripts/imports/%.yml,$(PS3)/stubs/lib%_stub.a,$(wildcard scripts/imports/*.yml))

.PHONY: ps3 check-ps3 test clean check-sdk
ps3: $(BUILD)/ps3air.sprx

check-sdk:
	@test -x "$(PPU_CC)" && test -x "$(PRX_GEN)" && test -x "$(NID_GEN)" && \
		test -x "$(MAKE_SPRX)" && test -f "$(PRX_LIB)/lv2-prx.specs" || { \
		echo "PS3DK with PRX support is required. Set PS3DEV and PS3DK or run scripts/build-ps3.sh." >&2; exit 1; }

$(PS3)/%.o: %.c Makefile | check-sdk
	@mkdir -p "$(@D)"
	"$(PPU_CC)" -std=gnu11 $(PS3_CFLAGS) $(INCLUDES) -DPS3AIR_PS3 -DNDEBUG \
		-fno-unwind-tables -fno-asynchronous-unwind-tables \
		-isystem "$(PS3DK)/ppu/include" -MMD -MP -c "$<" -o "$@"

$(PS3)/stubs/lib%_stub.a: scripts/imports/%.yml Makefile | check-sdk
	"$(NID_GEN)" archive --input "$<" --toolchain-bin "$(PPU_BIN)" --out-dir "$(@D)" --abi ilp32

$(PS3)/ps3air.elf: $(PS3_OBJECTS) $(PS3_STUBS) Makefile
	"$(PPU_CC)" -specs="$(PRX_LIB)/lv2-prx.specs" -nostdlib \
		-Wl,-q -Wl,-T,"$(PRX_LIB)/lv2-prx.ld" $(PS3_LDFLAGS) -o "$@" \
		$(PS3_OBJECTS) "$(PRX_LIB)/lv2-prx-crt.o" -L"$(PRX_LIB)" -llv2prx -llv2 \
		$(PS3_STUBS) -lc -lgcc

$(PS3)/ps3air.prx: $(PS3)/ps3air.elf scripts/fix-prx-toc.py
	python3 scripts/fix-prx-toc.py "$<" "$(PPU_BIN)/powerpc64-ps3-elf-objdump"
	"$(PRX_GEN)" build "$<" -o "$@"
	"$(PRX_GEN)" check "$@"

$(BUILD)/ps3air.sprx: $(PS3)/ps3air.prx
	"$(MAKE_SPRX)" "$<" "$@"

check-ps3: $(BUILD)/ps3air.sprx
	"$(PRX_GEN)" check "$(PS3)/ps3air.prx"

$(HOST)/test_mdns: tests/test_mdns.c src/mdns.c src/mdns.h Makefile
	@mkdir -p "$(@D)"
	$(CC) -std=gnu11 $(HOST_CFLAGS) $(INCLUDES) $(filter %.c,$^) -o "$@"

$(HOST)/test_player: tests/test_player.c src/player.c src/player.h Makefile
	@mkdir -p "$(@D)"
	$(CC) -std=gnu11 $(HOST_CFLAGS) $(INCLUDES) $(filter %.c,$^) -lm -o "$@"

$(HOST)/test_receiver: tests/test_receiver.c src/receiver.c src/receiver.h $(RAOP) \
		$(wildcard vendor/shairplay/*.h vendor/shairplay/crypto/*.h vendor/shairplay/alac/*.h) Makefile
	@mkdir -p "$(@D)"
	$(CC) -std=gnu11 $(HOST_CFLAGS) $(INCLUDES) $(filter %.c,$^) -pthread -lm -o "$@"

test: $(HOST_TESTS)
	@set -e; for test in $(HOST_TESTS); do "./$$test"; done

clean:
	rm -rf "$(BUILD)"

-include $(PS3_OBJECTS:.o=.d)
