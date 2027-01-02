CC = gcc
AR = ar

CPPFLAGS = -Iinclude

# C23 needs GCC 14 or newer; older compilers (GCC 13 on Ubuntu 24.04) only
# know it as c2x, which is enough for this code.
STD := $(shell echo 'int main(void) { return 0; }' | $(CC) -std=c23 -x c -fsyntax-only - 2>/dev/null && echo c23 || echo c2x)

# The static analyzer is GCC-only; clang rejects the flag.
ANALYZER := $(shell echo 'int main(void) { return 0; }' | $(CC) -fanalyzer -x c -fsyntax-only - 2>/dev/null && echo -fanalyzer)

CFLAGS = -std=$(STD) \
	     -Wall \
	     -Wextra \
	     -Wpedantic \
	     -Werror \
	     $(ANALYZER) \
	     -Wconversion \
	     -Wsign-conversion \
	     -Wshadow \
	     -Wformat=2 \
	     -Wundef \
	     -Wcast-qual \
	     -Wcast-align \
	     -Wwrite-strings \
	     -Wstrict-prototypes \
	     -Wmissing-prototypes \
	     $(OPT) \
	     -g

# Optimised by default so the test ROMs run quickly; override with OPT=-O0.
OPT ?= -O2

LDFLAGS =

# Sanitizer build: make clean && make SANITIZE=1 test
ifdef SANITIZE
# Undefined behaviour ends the run, so that a test cannot pass with it.
CFLAGS += -fsanitize=address,undefined -fno-sanitize-recover=all \
	  -fno-omit-frame-pointer
LDFLAGS += -fsanitize=address,undefined
endif

# MinGW and MSYS2 append .exe to executables.
ifeq ($(OS),Windows_NT)
EXE = .exe
# Every program is linked with a manifest that switches it to the UTF-8
# code page, so the char paths the core opens are UTF-8 there too.
WIN_RES = $(BUILD)/utf8_manifest.o
endif

BUILD = build

# Everything except main.c: the machine core, shared by the game, the
# tools and every test.
CORE_SRC = src/emulator.c \
	       src/emulator_boot_cgb.c \
	       src/emulator_link.c \
	       src/boot_palettes.c \
	       src/emulator_state.c \
	       src/state_io.c \
	       src/cpu.c \
	       src/cpu_alu.c \
	       src/cpu_ops.c \
	       src/cpu_cb.c \
	       src/bus.c \
	       src/interrupts.c \
	       src/timer.c \
	       src/speed.c \
	       src/serial.c \
	       src/ppu.c \
	       src/ppu_render.c \
	       src/dma.c \
	       src/hdma.c \
	       src/joypad.c \
	       src/apu.c \
	       src/audio_output.c \
	       src/cartridge.c \
	       src/atomic_file.c \
	       src/cartridge_save.c \
	       src/mapper_rom_only.c \
	       src/mapper_mbc1.c \
	       src/mapper_mbc2.c \
	       src/mapper_mbc3.c \
	       src/mapper_mbc5.c \
	       src/mapper_mbc7.c \
	       src/mapper_huc1.c \
	       src/mapper_huc3.c \
	       src/memory.c

CORE_OBJ = $(CORE_SRC:%.c=$(BUILD)/%.o)
CORE_LIB = $(BUILD)/libgbcore.a

GAMEBOY = gameboy$(EXE)
ROM_TEST = $(BUILD)/rom_test$(EXE)
FRAME_DUMP = $(BUILD)/frame_dump$(EXE)
SCREEN_TEST = $(BUILD)/screen_test$(EXE)
SDL_FRONTEND = $(BUILD)/gameboy-sdl$(EXE)

# The SDL front end is built on request (make sdl) and needs SDL2 and
# pkg-config. SDL headers are included as system headers so the strict
# warnings apply to our code only.
SDL_CFLAGS := $(shell pkg-config --cflags sdl2 2>/dev/null | sed "s/-I/-isystem /g")
SDL_LIBS := $(shell pkg-config --libs sdl2 2>/dev/null)

# The link cable over TCP, of the front end but without SDL.
LINK_OBJ = $(BUILD)/frontend/link.o $(BUILD)/frontend/dmg07.o
ifeq ($(OS),Windows_NT)
LINK_LIBS = -lws2_32
endif

# The printer at the end of the link cable and its files, also without SDL.
PRINTER_OBJ = $(BUILD)/frontend/printer.o $(BUILD)/frontend/prints.o \
	      $(BUILD)/tools/png_write.o

# The front-end tests require SDL headers and linking.
SDL_TEST_SRC = tests/test_sdl_audio.c tests/test_sdl_input.c \
	       tests/test_sdl_state.c tests/test_sdl_model.c \
	       tests/test_sdl_link.c tests/test_sdl_rumble.c \
	       tests/test_sdl_printer.c
TEST_SRC = $(filter-out $(SDL_TEST_SRC),$(wildcard tests/test_*.c))
ifneq ($(SDL_LIBS),)
TEST_SRC += $(SDL_TEST_SRC)
endif
TEST_BIN = $(TEST_SRC:tests/%.c=$(BUILD)/tests/%$(EXE))

ALL_OBJ = $(CORE_OBJ) \
	      $(BUILD)/src/main.o \
	      $(BUILD)/tools/rom_test.o \
	      $(BUILD)/tools/frame_dump.o 	      $(BUILD)/tools/screen_test.o 	      $(BUILD)/tools/png_read.o \
	      $(BUILD)/frontend/sdl_main.o $(LINK_OBJ) $(PRINTER_OBJ) \
	      $(TEST_SRC:%.c=$(BUILD)/%.o)

# Test ROMs that run headless and report through the serial port.
# dmg-acid2 reports through the screen, not the serial port, and is checked
# by tests/test_acid2.c instead. The dmg_sound ROMs report through cartridge
# RAM, which rom_test reads back through the battery save.
ROM_TESTS = roms/[0-9]*.gb roms/cpu_instrs.gb roms/mem_timing.gb \
	    roms/dmg_sound/*.gb


.PHONY: all clean test rom-test check sdl mooneye mooneye-cgb microtest mealybug blargg \
	mealybug-cgb cgb-acid2 blargg-cgb mealybug-dma \
	strikethrough strikethrough-cgb \
	age age-cgb

# Keep object files between runs so unchanged tests are not rebuilt.
.SECONDARY:


all: $(GAMEBOY)


$(GAMEBOY): $(BUILD)/src/main.o $(CORE_LIB) $(WIN_RES)
	$(CC) $(LDFLAGS) $^ -o $@


$(ROM_TEST): $(BUILD)/tools/rom_test.o $(CORE_LIB) $(WIN_RES)
	$(CC) $(LDFLAGS) $^ -o $@


$(FRAME_DUMP): $(BUILD)/tools/frame_dump.o $(BUILD)/tools/png_write.o $(CORE_LIB) $(WIN_RES)
	$(CC) $(LDFLAGS) $^ -o $@


$(SCREEN_TEST): $(BUILD)/tools/screen_test.o $(BUILD)/tools/png_read.o $(CORE_LIB)
	$(CC) $(LDFLAGS) $^ -o $@


$(SDL_TEST_SRC:%.c=$(BUILD)/%.o): CPPFLAGS += $(SDL_CFLAGS)
# On Windows SDL links GUI programs, whose failed assert() opens a box and
# waits for a click. The tests are console programs, which print it and stop.
$(SDL_TEST_SRC:%.c=$(BUILD)/%$(EXE)): $(BUILD)/%$(EXE): $(BUILD)/%.o $(LINK_OBJ) $(PRINTER_OBJ) $(CORE_LIB) $(WIN_RES)
	$(CC) $(LDFLAGS) $^ $(filter-out -mwindows,$(SDL_LIBS)) $(LINK_LIBS) -o $@

# This one runs two copies of the program.
$(BUILD)/tests/test_sdl_link$(EXE): | $(SDL_FRONTEND)

$(BUILD)/tests/test_link$(EXE): $(BUILD)/tests/test_link.o $(LINK_OBJ) $(CORE_LIB) $(WIN_RES)
	$(CC) $(LDFLAGS) $^ $(LINK_LIBS) -o $@

# More objects for some tests; the rule for all of them links what it is given.
$(BUILD)/tests/test_frame_dump$(EXE): $(BUILD)/tools/png_write.o
$(BUILD)/tests/test_printer$(EXE): $(BUILD)/frontend/printer.o
$(BUILD)/tests/test_dmg07$(EXE): $(BUILD)/frontend/dmg07.o
$(BUILD)/tests/test_emulator_printer$(EXE): $(BUILD)/frontend/printer.o
$(BUILD)/tests/test_prints$(EXE): $(PRINTER_OBJ) $(BUILD)/tools/png_read.o
$(BUILD)/tests/test_sdl_printer$(EXE): $(BUILD)/tools/png_read.o

# SDL include flags apply to the front end only.
$(BUILD)/frontend/sdl_main.o: CPPFLAGS += $(SDL_CFLAGS)


$(SDL_FRONTEND): $(BUILD)/frontend/sdl_main.o $(LINK_OBJ) $(PRINTER_OBJ) $(CORE_LIB) $(WIN_RES)
	$(CC) $(LDFLAGS) $^ $(SDL_LIBS) $(LINK_LIBS) -o $@


# The manifest as resource 1 of type 24 (RT_MANIFEST). The linker drops
# MinGW's default manifest in its favour.
$(WIN_RES): windows/utf8.manifest
	@mkdir -p $(dir $@)
	echo '1 24 "$<"' | windres -o $@


sdl:
ifeq ($(SDL_LIBS),)
	@echo "SDL2 not found: install libsdl2-dev and pkg-config" >&2; exit 1
else
	@$(MAKE) --no-print-directory $(SDL_FRONTEND)
endif


$(CORE_LIB): $(CORE_OBJ)
	$(AR) rcs $@ $^


# Tests run from the repository root: they read opcodes.json and roms/.
$(BUILD)/tests/%$(EXE): $(BUILD)/tests/%.o $(CORE_LIB) $(WIN_RES)
	$(CC) $(LDFLAGS) $^ -o $@


$(BUILD)/%.o: %.c
	@mkdir -p $(dir $@)
	$(CC) $(CPPFLAGS) $(CFLAGS) -MMD -MP -c $< -o $@


# Tests rely on assert(), so they are always built with assertions on, even
# if NDEBUG sneaks in through CFLAGS.
$(BUILD)/tests/%.o: CFLAGS += -UNDEBUG

# With MinGW's headers the analyzer does not see that a failed assert() stops
# the program, and takes every pointer a test has checked for NULL. On Linux it
# does, and there the tests are analysed.
ifeq ($(OS),Windows_NT)
$(BUILD)/tests/%.o: CFLAGS += $(if $(ANALYZER),-fno-analyzer)
endif


test: $(TEST_BIN)
	@for test in $(TEST_BIN); do \
		echo "== $$test"; \
		$$test || exit 1; \
	done


# Runs every test ROM under a cycle budget and checks for "Passed". The model
# is given, here and in the scripts below, so that the suites do not depend on
# the default.
rom-test: $(ROM_TEST)
	@status=0; \
	for rom in $(ROM_TESTS); do \
		$(ROM_TEST) "$$rom" --model dmg || status=1; \
	done; \
	exit $$status


# Everything: the unit tests and the Blargg test ROMs.
check: test rom-test


# The Mooneye test suite: the ROMs that apply to a DMG, or those that apply to
# a Game Boy Color with a CPU CGB C. Downloads it into roms/mooneye on
# first use; see tools/mooneye.sh. Not part of check because it needs the
# network and not every ROM passes yet.
mooneye: $(ROM_TEST)
	tools/mooneye.sh dmg $(ROM_TEST)


mooneye-cgb: $(ROM_TEST)
	tools/mooneye.sh cgb $(ROM_TEST)


# The gbmicrotest ROMs, checked on a real DMG. Downloads the test ROM
# collection into roms/testroms on first use; see tools/testroms.sh.
microtest: $(ROM_TEST)
	tools/testroms.sh microtest $(ROM_TEST)


# ROMs from the same collection that show their result on screen. They are
# compared with the screenshots of a real DMG, pixel for pixel.
mealybug: $(SCREEN_TEST)
	tools/testroms.sh mealybug $(SCREEN_TEST)

# The same ROMs on a Game Boy Color, against the pictures of a CPU CGB C.
mealybug-cgb: $(SCREEN_TEST)
	tools/testroms.sh mealybug-cgb $(SCREEN_TEST)

blargg: $(SCREEN_TEST)
	tools/testroms.sh blargg $(SCREEN_TEST)


# The acid2 ROMs on a Game Boy Color, in CGB mode and in compatibility mode,
# compared with the collection's pictures, every colour exactly.
cgb-acid2: $(SCREEN_TEST)
	tools/testroms.sh cgb-acid2 $(SCREEN_TEST)

# Blargg's interrupt_time, at both CPU speeds, and cgb_sound on a Game Boy Color.
blargg-cgb: $(SCREEN_TEST)
	tools/testroms.sh blargg-cgb $(SCREEN_TEST)

# The mealybug ROMs for the VRAM DMA of a Game Boy Color, which say themselves
# whether they pass.
mealybug-dma: $(ROM_TEST)
	tools/testroms.sh mealybug-dma $(ROM_TEST)

# What the PPU reads of OAM during an OAM DMA, on a DMG and on a Game Boy Color.
strikethrough strikethrough-cgb: $(SCREEN_TEST)
	tools/testroms.sh $@ $(SCREEN_TEST)


# The AGE test ROMs, on a DMG and on a Game Boy Color. Most leave a verdict in
# the registers; the others are compared with their pictures.
age: $(ROM_TEST) $(SCREEN_TEST)
	tools/testroms.sh age $(ROM_TEST) $(SCREEN_TEST)

age-cgb: $(ROM_TEST) $(SCREEN_TEST)
	tools/testroms.sh age-cgb $(ROM_TEST) $(SCREEN_TEST)


-include $(ALL_OBJ:.o=.d)


clean:
	rm -rf $(BUILD)
	rm -f $(GAMEBOY)


