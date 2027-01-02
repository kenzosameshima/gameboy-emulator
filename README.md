# Game Boy Emulator Core

An incremental C23 Game Boy emulator core. It has a complete SM83 CPU, a Bus, Memory, a Cartridge with ROM-only, MBC1, MBC2, MBC3, MBC5, MBC7, HuC1 and HuC3 mappers, interrupts, a Timer, a Serial port, a PPU, OAM DMA, a joypad and an APU (sound), and it passes Blargg's CPU instruction, memory timing, sound, `halt_bug`, `instr_timing` and `oam_bug` test ROMs, the dmg-acid2 picture test, all 94 DMG Mooneye acceptance ROMs, and 480 of the 513 gbmicrotest ROMs that were checked on a real DMG.

The core is headless: the PPU draws into a framebuffer of 16-bit pixels that a front end reads with `emulator_framebuffer()`, and the front end reports held buttons with `emulator_set_buttons()`. `frontend/sdl_main.c` is such a front end (SDL2, built with `make sdl`), so Tetris and Pokémon Red can be played with sound. The core queues mixed stereo frames at a rate the front end chooses (`emulator_set_audio_sample_rate()`, `emulator_take_audio()`). Test ROMs run because they report their results through the serial port, and `tools/frame_dump` saves the screen as a PNG, optionally with scripted button presses.

## Current Architecture

```text
main.c            tools/rom_test.c
    \                /
     v              v
          emulator.h
              |
              v
          emulator.c  ---- owns and steps every component
              |
              +-- CPU  (cpu.c, cpu_ops.c, cpu_cb.c, cpu_alu.c)
              +-- Bus
              +-- Memory
              +-- Cartridge (ROM-only, MBC1, MBC2, MBC3, MBC5, MBC7, HuC1, HuC3)   [mapper seam: src/mapper.h]
              +-- InterruptRegisters (interrupts.c)
              +-- Timer
              +-- Serial
              +-- Ppu (ppu.c, ppu_render.c)
              +-- Dma (dma.c)
              +-- Hdma (hdma.c)                  the CGB's VRAM DMA
              +-- Joypad (joypad.c)
              +-- Apu (apu.c)
              +-- AudioOutput (audio_output.c)   host side: resamples the Apu's mix, queues frames
              +-- HardwareMode (hardware.h)      which console this is; components read it through a pointer
```

`main.c` and `tools/rom_test.c` only use the opaque `Emulator` API. `Emulator` owns the machine components by value. The Bus routes accesses to Cartridge, Memory, Timer, Serial, and the interrupt registers; the CPU uses the Bus for memory and takes the interrupt registers as its own dependency (`cpu_init(cpu, bus, interrupts)`), so it never reaches through the Bus.

### Timing model

Time is modelled per M-cycle (4 T-cycles). The CPU spends time only through a few primitives: a bus access followed by a 4 T-cycle tick, or an explicit idle tick for an internal delay. An idle tick in which the 16-bit incrementer puts an address on the bus (`INC rr`, `DEC rr`, SP before a push) goes through `cpu_idle_increment`, and a read whose register is incremented in the same M-cycle (`LD A,[HL+]`, a pop's first read) through `cpu_read8_increment`, because the OAM bug sees those addresses. After each tick the CPU calls a tick handler, which is how the Emulator advances the other components in lockstep with the instruction. The Timer records which bits of the system counter fell during the M-cycle, from counting or from a DIV write the CPU made just before the tick, and the tick hands that set to Serial and the APU, which are clocked by those edges:

```text
emulator_step()
    |
    +--> cpu_step()
            |
            +--> cpu_read8 / cpu_write8 / cpu_idle     (one M-cycle each)
                    |
                    +--> bus access, then tick handler
                            |
                            +--> emulator_tick(): timer_step, then the
                                 counter edges it took to serial_step and
                                 apu_step (with audio_output_step just
                                 before it), then dma_step, ppu_step and
                                 cartridge_step
```

A bus access therefore sees the machine as it is after all the earlier M-cycles of the same instruction. `cpu_step()` returns the total T-cycles of the step, which is what was ticked; the time of a CGB's [VRAM DMA](#vram-dma) that falls in it is not in it. Any future component that runs off the CPU clock (PPU, DMA, APU) is added in `emulator_advance()`, which the tick handlers call: one for CGB mode, with double speed and the VRAM DMA, and one without them for the other two machines.

## Implemented Features

### Emulator

- Opaque `Emulator` type.
- Create, ROM load, step, run, stop, and destroy operations.
- `emulator_run_cycles(n)` runs for a T-cycle budget, which it can exceed by less than one step: up to 24 T-cycles, and up to 4,100 more on a CGB when a VRAM DMA falls in the step. `emulator_run()` runs until stopped, stalled, or an error occurs. `emulator_stop()` is async-signal-safe and can be called from the serial callback. A request made before the loop starts is not lost: the next run returns immediately and consumes it.
- Typed results (`EmulatorStatus`) instead of bare integers. `EMULATOR_OK` is zero.
- An undefined opcode locks the CPU, and the rest of the machine goes on: `emulator_step()` and the runs return `EMULATOR_ERROR_ILLEGAL_OPCODE`, `emulator_run_frame()` after a whole frame, and `emulator_get_fault()` gives the exact instruction (PC of the opcode and the opcode itself). Loading another ROM or a save state ends it.
- `EMULATOR_STALLED` reports a CPU halted with nothing able to wake it (HALT with `IE = 0`), instead of spinning forever. STOP is never reported, because a button press can end it. The rule lives in `cpu_is_stalled()`, next to the wake rules in `cpu_step()`.
- `emulator_set_serial_output()` receives every byte the program sends over the serial port.
- `emulator_run_linked()` runs two emulators joined by a link cable, and `emulator_set_link()` and `emulator_link_clock()` join one to anything else; see [Serial](#serial).
- `emulator_set_model()` chooses the console the next ROM load starts; see [Models](#models).
- Loading a ROM resets CPU, Memory, Timer, Serial, interrupt state, and the cycle counter. A failed load preserves the previously loaded Cartridge.

### Models

The ROM's header chooses the machine unless a front end asks for one with `emulator_set_model()`, or the user with `--model`:

| Model | The machine |
| --- | --- |
| `dmg` | A Game Boy (DMG), for every ROM. |
| `cgb` | A Game Boy Color with a CPU CGB C, for every ROM. |
| `auto` | A Game Boy Color for a ROM whose header names it (byte `0x143` is `0x80` or `0xC0`), otherwise a DMG. The default. |

The choice takes effect at the next ROM load and stays for later ones. `emulator_is_cgb()` says what the machine is now.

A Game Boy Color runs a ROM without that flag in DMG compatibility mode, with its own features locked. So there are three machines, and `HardwareMode` (`include/hardware.h`) names them: a DMG, a CGB in compatibility mode and a CGB in CGB mode. `Emulator` holds the one value. A component that needs it keeps a pointer to it and asks `hardware_is_cgb()` (the console, for what the chip itself does) or `hardware_in_cgb_mode()` (the locked features); the Bus, Memory, the PPU, the APU, Serial, the speed switch and the VRAM DMA do so far.

**What the CGB model does today** is start as the real console does, leave out the DMG's OAM bug, and have the CGB's memory banks, undocumented registers, memory behind OAM, colours, double speed, VRAM DMA and sound, below. The PPU has the timing of a CPU CGB C where test ROMs show it (see [PPU](#ppu)). It passes cgb-acid2, Blargg's `interrupt_time` and `cgb_sound`, mealybug's DMA ROMs and all 27 of its pictures of that console. It lacks the infrared port.

The CGB has two 8 KiB banks of VRAM, of which `VBK` (`FF4F`) picks the one the CPU and the OAM DMA see, and eight 4 KiB banks of work RAM: `C000-CFFF` is bank 0 and `D000-DFFF` the bank in `SVBK` (`FF70`), where 0 means 1. Echo RAM follows. A DMG has none of the registers below but `SC`; they read `FF` there and ignore writes. What they read on a CGB:

| Register | CGB mode | Compatibility mode |
| --- | --- | --- |
| `SC` (`FF02`) | `7C` or bits 7, 1 and 0 | `7E` or bits 7 and 0, as on a DMG |
| `KEY1` (`FF4D`) | `7E` or the speed in bit 7 and the armed switch in bit 0 | `FF`; writes do nothing |
| `VBK` (`FF4F`) | `FE` or the bank in bit 0 | `FE`; the bank stays 0 (assumed to ignore writes) |
| `HDMA1` to `HDMA4` (`FF51-FF54`) | `FF` | `FF`; writes do nothing |
| `HDMA5` (`FF55`) | see [VRAM DMA](#vram-dma) | `FF`; writes do nothing |
| `BCPS`, `OCPS` (`FF68`, `FF6A`) | `40` or bits 7 and 0-5 | the same |
| `BCPD`, `OCPD` (`FF69`, `FF6B`) | the byte of palette memory; `FF` while the PPU draws | `FF`; writes do nothing |
| `OPRI` (`FF6C`) | `FE` or bit 0 | `FF`; writes do nothing |
| `SVBK` (`FF70`) | `F8` or the bank in bits 0-2 | `FF`; the bank stays 1 (assumed to ignore writes) |
| `FF72`, `FF73` | all bits kept | all bits kept |
| `FF74` | all bits kept | `FF` |
| `FF75` | `8F` or bits 4-6 (`8F` assumed) | `8F` or bits 4-6 |
| `PCM12`, `PCM34` (`FF76`, `FF77`) | see [APU](#apu); writes do nothing | the same |

The sources are Pan Docs and Mooneye's `boot_hwio-C` and `unused_hwio-C`, and SameBoy for the writes compatibility mode ignores and for `OPRI` in CGB mode; `src/memory.c`, `src/ppu.c`, `src/speed.c`, `src/serial.c` and `src/apu.c` name the one for each value. Pan Docs and Mooneye disagree about compatibility mode: Pan Docs has `BCPS` and `OCPS` read `FF` and the data registers work without moving the index, but on a real console the Mooneye ROMs read `C8` and `D0` after the boot ROM, and `FF` from the data registers. The registers follow Mooneye.

**Behind OAM.** `FEA0-FEFF`, which programs should leave alone, has 24 bytes of memory on a CPU CGB C, in both modes: bits 3 and 4 of the address are ignored, so each byte answers at four addresses. The PPU does not use them. A DMG has nothing there; reads give `00` and writes do nothing. On both the area is closed whenever OAM is, by the PPU or the OAM DMA, and then reads `FF`. SameBoy and gambatte agree on this, Pan Docs too where it says anything, and gambatte's `busypushFEA1` and `busypushFF01` ROMs show it. The memory starts at 0 here; what a real console has there at power on is not known. Other CGB revisions differ and are not modelled.

**Colours.** Palette memory holds 8 background and 8 sprite palettes of 4 RGB555 colours, low byte first. `BCPS` and `OCPS` are the index of a byte in each, and `BCPD` and `OCPD` the byte. With bit 7 of the index set, every write to the data register moves it on, from 63 to 0, also a write that is dropped because the PPU is drawing (mode 3).

- In CGB mode every tile of the background and the window has attributes, at the tile's place on the map in VRAM bank 1: bits 0-2 the palette, bit 3 the tile's bank, bit 5 the X flip, bit 6 the Y flip and bit 7 priority over sprites. A sprite's flags name its palette in bits 0-2 and its bank in bit 3. `BGP`, `OBP0` and `OBP1` do nothing.
- `LCDC` bit 0 does not switch the background off in CGB mode. While it is clear, sprites are over the background whatever the other bits say. While it is set, color 1 to 3 of the background is over a sprite if the tile's or the sprite's bit 7 is set.
- Where sprites overlap, the first in OAM wins in CGB mode, and the leftmost, then the first in OAM, in compatibility mode. The boot ROM chooses that through `OPRI`; a program's write to `OPRI` reads back in CGB mode but changes nothing (SameBoy; Pan Docs has it as unverified).
- In compatibility mode a DMG game keeps the DMG's rules, and the shade picks the colour: through `BGP` in background palette 0, through `OBP0` in sprite palette 0 and through `OBP1` in sprite palette 1.
- `WX` matching at a tile boundary with the window off adds no blank pixel on a CGB, unlike on a DMG.
- The window starts only if it is on at the dot `WX` matches and the one before, and switching it off in the 6 dots of its start gives those dots back. `WX` 166 starts it at the last column of the same line. See [the PPU](#ppu).

**Double speed.** In CGB mode a program sets bit 0 of `KEY1`, which arms the switch and is the only bit it can write, and runs `STOP`. `SpeedSwitch` (`speed.c`) holds the two bits. At double speed the CPU, the timer with `DIV`, Serial and the OAM DMA run twice as fast; the PPU, the APU, the audio output and the cartridge's clock keep their pace, so an M-cycle, always 4 T-cycles of the CPU, is 2 of theirs. `emulator_cycles()` and every budget go by real time at both speeds.

- `STOP` with the switch armed follows the flowchart in Pan Docs. With no interrupt pending it is 2 bytes long, resets `DIV`, changes the speed, disarms the switch and leaves the CPU in `HALT` for 32,769 M-cycles of the new speed: 65,546 T-cycles in all going to double speed and 131,080 going back. That length is the one the AGE test ROMs `spsw-div` measure on a CGB; Pan Docs' own text gives 2050 M-cycles, marked as unverified.
- During the pause the timer and `DIV` count at the new speed (AGE `spsw-div`, `spsw-tima`), the PPU, the APU and Serial go on, and the OAM DMA stands still. An enabled interrupt ends the pause.
- With an enabled interrupt already pending, `STOP` is 1 byte long and there is no pause. The speed changes, and `DIV` is reset, in the first M-cycle of the interrupt's dispatch. AGE `spsw-interrupts-cgbBC` shows with `DIV` and `TIMA` that the handler starts 4 M-cycles after the reset on a CPU CGB C, for every interrupt and in both directions; on a CPU CGB E it is 5. That this M-cycle still runs at the old speed is assumed.
- With a button held that `P1` selects, the speed does not change, `DIV` is not reset and the switch stays armed: `STOP` is then a `HALT`, or nothing at all with an interrupt pending.
- With no switch armed, and on the other two machines, `STOP` does what it does on a DMG.
- The `DIV` reset counts in `TIMA` and clocks the APU's sequencer if the bit they watch was set, like a write to `DIV` does, but a bit of the upper 8, the ones `DIV` shows, must have been set for an M-cycle. That matters to the slowest `TIMA` rate and the sequencer (gambatte `speedchange`, AGE `spsw-tima` and `spsw-ch2-lc-delay`).
- Going back to normal speed costs the PPU a dot against the CPU (AGE `spsw-mode0`), and the APU a T-cycle.
- The APU runs on a clock of 4 T-cycles of its own, and those lost T-cycles shift the CPU's M-cycles against it (`Apu.phase`). While the shift is odd, the sequencer's ticks, and so the length counters, are an M-cycle late at double speed: the first time after the APU was switched on that the CPU goes there, but not the second, and so on. The numbers are fitted; all 242 `speedchange` ROMs of gambatte that run on a CPU CGB C pass with them.
- At double speed the CPU sees some of the PPU's events on other dots: `src/ppu.c` has them in a table, with the ROMs that show each.

Not modelled: the picture that the pause can spoil, because the PPU keeps the access to VRAM and OAM it had at the `STOP`.

The boot ROM picks the palettes of a DMG game by its title, and so does this (`src/boot_palettes.c`). For a game of Nintendo's it adds up the 16 bytes of the title and looks the sum up in a table; where several titles share a sum, the fourth letter tells them apart. Any other game, and any title not in the table, gets green and blue for the background and red for the sprites.

A real console also lets the player pick other palettes by holding buttons while the logo shows. `emulator_set_boot_buttons()` says which are held during the boot of the next ROM load and of those after it, and the SDL front end has `--palette` for it. A direction, alone or with A or B, gives one of 12 palettes to any DMG game, whoever published it. Any other mask picks none: the boot ROM compares all the held buttons with those 12, so Start or Select, two directions or A with B leave the title's palettes. `B`, `HL` and the logo on the map still go by the title; a held button leaves the joypad interrupt requested (`IF` `11`). A DMG, and a CGB running a game made for it, ignore the setting.

| Buttons | Background | Sprite palette 0 | Sprite palette 1 |
| --- | --- | --- | --- |
| Up | brown | brown | brown |
| Up + A | red | green | blue |
| Up + B | dark brown | brown | brown |
| Left | blue | red | green |
| Left + A | dark blue | red | brown |
| Left + B | gray | gray | gray |
| Down | pastel | pastel | pastel |
| Down + A | yellow and red | yellow and red | yellow and red |
| Down + B | yellow | blue | green |
| Right | green | green | green |
| Right + A | green and blue | red | red |
| Right + B | inverted | inverted | inverted |

The names of the colours only tell them apart; the values are in `tests/test_boot_palettes.c`.

Its boot state is in `src/emulator_boot_cgb.c`, with the source of each value:

| | CGB mode | Compatibility mode |
| --- | --- | --- |
| `AF` `BC` `DE` `HL` | `1180` `0000` `FF56` `000D` | `1180` `xx00` `0008` `007C` |
| `P1` | `CF` | `FF` |
| `DIV` counter | `1EA0` | `2678` |
| PPU | dot 166 of line 144 | dot 398 of line 153, as on a DMG (assumed) |
| `DMA` (`FF46`) | `00` | `00` |
| Wave RAM | `00 FF 00 FF ...` | `00 FF 00 FF ...` |
| Channel 1 | on at volume 0, frequency `7C1`, length 64, 148 T-cycles before duty step 7 | the same (its place in the waveform assumed) |
| Background palettes | all white | palette 0 by the title or the buttons held (`7FFF` `1BEF` `6180` `0000` for an unknown one), the others white |
| Sprite palettes | first byte `00`, the others random; here `00` | palettes 0 and 1 by the title or the buttons held (`7FFF` `421F` `1CF2` `0000` for an unknown one), the others random; here `00` |
| `BCPS`, `OCPS` | `C0`, `C1` | `C8`, `D0` |
| `OPRI` | `FE` | `FF` |
| Logo in the tile map | no | only when `B` is `43` or `58`; `HL` is then `991A` |

`xx`, the value of `B`, is the sum of the title bytes (`0134`-`0143`) for a game published by Nintendo, else 0. How long the boot ROM runs, and so the `DIV` counter and the place in the frame, depends on the header. `2678` was measured by a Mooneye ROM in compatibility mode. The values for CGB mode are the only ones that fit what the gambatte ROMs `div/start_inc_*` and `display_startstate` read on a CPU CGB C.

### Cartridge

- ROM file loading with transactional replacement.
- Header parsing for the cartridge type, RAM size and CGB flag.
- A ROM marked as Game Boy Color only (`0x143` = `0xC0`) still loads and runs on a DMG. `emulator_requires_cgb()` reports it, and unless the machine is a CGB both programs warn on stderr that it may not work; the SDL front end also says so in the window title. A colour-enhanced ROM that supports the DMG (`0x80`) gets no warning.
- A mapper seam (`MapperOps` in `src/mapper.h`): `Cartridge` keeps loading, header parsing and the ROM and RAM buffers, and each mapper (ROM-only, MBC1, MBC2, MBC3, MBC5, MBC7, HuC1, HuC3) is an adapter in its own file that decides how addresses map into them and holds its own registers. A new mapper is one new file plus a header-type entry.
- ROM-only and MBC1 (`0x00`-`0x03`): ROM bank switching (5 + 2 bits, bank 0 remapped to 1), banking mode, RAM enable, and RAM banking. Bank numbers wrap to the ROM size. A 1 MiB ROM with the Nintendo logo at the start of at least two of its 256 KiB sections is treated as a multicart: 4 bank bits inside a game and the game picker shifted by 4.
- MBC3 (`0x0F`-`0x13`): 7-bit ROM banking (bank 0 remapped to 1), RAM banking, and the real-time clock on the timer variants (`0x0F`, `0x10`). The clock registers (seconds, minutes, hours, 9-bit day, halt, day carry) are read through the latch (write 0 then 1 to `6000-7FFF`), writing the seconds restarts the current second, and the clock runs off the CPU clock (4194304 T-cycles per second), so it is deterministic. Pokémon Red/Blue (`0x13`) loads and runs. The clock is part of the battery save.
- MBC2 (`0x05`, `0x06`): a 4-bit ROM bank register and 512 half-bytes of built-in RAM, both programmed through `0000-3FFF` where address bit 8 picks the register; the RAM reads with the top nibble set and repeats through `A000-BFFF`.
- MBC5 (`0x19`-`0x1E`): 9-bit ROM banking up to 8 MiB where bank 0 is a real choice for the switchable window, and RAM banking up to 128 KiB. On the rumble types (`0x1C`-`0x1E`) bit 3 of the RAM bank register switches the motor instead, which leaves 8 RAM banks. `emulator_take_rumble()` gives the share of emulated time the motor was on since the last call, the strength a game makes by pulsing it.
- MBC7 (`0x22`): 7-bit ROM banking up to 2 MiB, with bank 0 a real choice, a two-axis accelerometer (ADXL202E) and a serial EEPROM (93LC56) in the place of RAM; see [MBC7](#mbc7).
- HuC1 (`0xFF`): 6-bit ROM banking where bank 0 is a real choice, and RAM banking. The RAM is never disabled: `0000-1FFF` only chooses between it and the infrared port (`0x0E`). The port reads `0xC1` when it sees light and `0xC0` when not, and bit 0 of a write switches the cartridge's own light: `emulator_set_infrared_light()` and `emulator_infrared_led()` are the two ends for a host.
- HuC3 (`0xFE`): 7-bit ROM banking where bank 0 is a real choice, RAM banking, and the register at `0000-1FFF` that shows the RAM read-only (`0`), the RAM (`A`), the command (`B`), answer (`C`) and semaphore (`D`) of the cartridge's microcontroller, or the infrared port (`E`, no light seen). The commands read and write its 256 half-bytes of memory, among them the alarm, read and set the clock, and play a tone: 12 bits of minutes since midnight and 12 of days. The clock runs off the CPU clock like the MBC3's and is part of the battery save. What memory a game can write, how the registers share their bits, and that setting the time needs a 1 in `06` and a 0 in `07` come from tests on cartridges (the "HuC-3 research" thread on gbdev.gg8.se, by the author of gambatte's HuC3 code), which Pan Docs does not have yet. They also contradict it on one point: setting the time does not move the alarm at `58`-`5D`.
- Unsupported cartridge types are rejected at load time instead of running with the wrong mapping. `cartridge_load()` reports why through `CartridgeLoadStatus` (unreadable file, out of memory, unsupported type), `emulator_load_rom()` maps that to distinct `EmulatorStatus` values, and `emulator_get_unsupported_cartridge_type()` returns the header type byte, so an MBC6 game (`0x20`) is reported as an unsupported header type `0x20`.
- Battery saves: `emulator_save_battery()` and `emulator_load_battery()` keep the cartridge RAM of a battery cartridge (types `0x03`, `0x06`, `0x0F`, `0x10`, `0x13`, `0x1B`, `0x1E`, `0x22`, `0xFE` and `0xFF`) in a raw dump that other emulators read too, plus the 48-byte clock footer that BGB and VBA-M use for MBC3 timer cartridges. A HuC3 adds the 136 bytes that mGBA writes instead: its memory, two half-bytes to a byte with the lower index in the low half, and the time at which the minute in it began as a 64-bit value; SameBoy's 17-byte footer is not read. Loading adds the time that passed since the save to a running clock. The core has no clock of its own, so the caller passes the time in. A save is written to a temporary file and renamed into place, and a load that fails changes nothing.

#### MBC7

`A000-AFFF` shows registers, picked by address bits 4 to 7, once `0A` is written to `0000-1FFF` and `40` to `4000-5FFF`.

- **Tilt.** Writing `55` to `A000` erases the sample, which then reads `8000` on both axes, and `AA` to `A010` takes a new one, but only after an erase. X is in `A020` and `A030`, Y in `A040` and `A050`, low byte first: `81D0` when level and `70` less for each g towards the right or the bottom. The front end reports the tilt in g with `emulator_set_tilt()` and asks `emulator_has_tilt_sensor()` whether there is anything to tilt. Values are kept within the 2 g the sensor measures.
- **EEPROM.** `A080` is its pins: `CS` (bit 7), `CLK` (6), `DI` (1) and `DO` (0). It has 128 words of 16 bits and all seven commands: `READ`, also of several words in a row, `WRITE`, `ERASE`, `WRAL`, `ERAL`, and `EWEN` and `EWDS`, which allow and forbid the other four. A program cycle starts when `CS` goes low after the last bit of a command and takes the datasheet's typical time: 4 ms for a word, 8 ms for `ERAL`, 16 ms for `WRAL`. In that time `DO` reads 0 with `CS` high, and commands are ignored.
- **Battery save.** The EEPROM, 256 bytes, each word with its high byte first. That is what mGBA and VBA-M write, and what gblinkpy reads from a real cartridge. SameBoy writes the low byte first on a little-endian computer, so its saves need their bytes swapped in pairs.

The registers, the numbers and the commands are those of Pan Docs and of the EEPROM's datasheet (Microchip DS21712). Assumed, since nothing found settles them: that `4000-7FFF` shows bank 1 at power on and that bank 0 can be chosen (Pan Docs asks for confirmation; SameBoy, mGBA and MAME allow it), that only exactly `0A` enables (as in SameBoy and mGBA; MAME looks at the low four bits), that a floating `DO` reads 1, that a new EEPROM is all `FF`, and that a read goes on from the last word to the first.

### CPU

The full SM83 instruction set is implemented: all 245 defined unprefixed opcodes and all 256 CB-prefixed opcodes. The 11 undefined opcodes (`D3 DB DD E3 E4 EB EC ED F4 FC FD`) lock the CPU for good, with PC left on the opcode: no interrupt gets it out, while the picture, the sound and the timer go on. gambatte's `undef_ops` ROMs show it for ten of them on both consoles, and `DD` is taken to be the same. The SDL front end says once why the game hangs and keeps the window open. What the OAM DMA and an HBlank transfer of the VRAM DMA do with a locked CPU is not known; here the first goes on and the second copies nothing more.

The decoder is algorithmic. Opcodes are split into `x`, `y`, `z` bit fields, so the 3-bit register operand, the ALU operation, and the CB operations are each handled in one place rather than one `case` per opcode.

`STOP` skips its second byte and stops the CPU until a joypad interrupt is requested. On a CGB it also changes the speed (see [Models](#models)). `HALT` and `EI` delay behave as described in the next section.

### Interrupts

Implemented interrupt registers and sources:

| Source | Bit | Vector |
|---|---:|---:|
| VBlank | 0 | `0x0040` |
| LCD STAT | 1 | `0x0048` |
| Timer | 2 | `0x0050` |
| Serial | 3 | `0x0058` |
| Joypad | 4 | `0x0060` |

`IF` is at `0xFF0F` and `IE` at `0xFFFF`. Hardware components raise interrupts with `interrupts_request()`. Dispatch takes 5 M-cycles (20 T-cycles). The first three leave the stack alone, the fourth pushes the high byte of PC and the fifth the low byte (gambatte's `oamdma_src0000_busyint0002`, where the two bytes land in an OAM DMA, on both consoles; SameBoy has the same). IF is still being cleared in the first half of the last M-cycle, so the same interrupt requested again there is lost; in the second half it is kept (gambatte's `*_late_retrigger_*`, with every source but the joypad, which is assumed to be the same). The timer and the serial port request in the second half on a DMG and in the first on a CGB. The interrupt is chosen by `IE` as it is after the high byte of PC has been pushed, so a push that lands there (SP at 0000) can cancel the dispatch (PC becomes 0 and IF is left alone) or redirect it to a lower priority interrupt. `IF` is looked at an M-cycle later, right before the low byte is pushed: an interrupt of higher priority requested by then goes first (gambatte's `late_m0irq_vs_tima_*`), and a low byte that lands on `IF` itself does not change the choice. A write to `IF` also decides about what the PPU requests on the first dot after it, so a 0 clears that too, and a dot later is too late (gambatte's `m2int_m0irq_scx3_ifw_*` and `..scx4_ifw_*`, for HBlank; the PPU's other requests are taken to be the same). `IF` reads with its upper three bits set, and `IE` keeps all eight bits. Priority and vectors are pure functions in `interrupts.c` (`interrupts_highest_priority()`, `interrupts_vector()`).

HALT behavior distinguishes:

- CPU halted without pending interrupt.
- HALT wake-up when an interrupt is pending but IME is disabled: HALT ends with no delay of its own and the next instruction runs at once.
- Direct interrupt service when IME is enabled.
- The HALT bug: a HALT executed with an enabled interrupt already pending does not halt. With IME off the byte after it is read twice (PC is not incremented for the next fetch); with IME on, or turning on through an `EI` right before the HALT, the interrupt is dispatched next and pushes the HALT's own address, so the HALT runs again after `RETI`.

A CPU waiting in HALT samples the interrupt flags earlier in an M-cycle than one between instructions, so a request that falls late in a cycle is noticed by it one cycle later. Requests carry that: `interrupts_request_late()` marks the timer overflow, the end of a serial transfer (assumed to be like the timer, whose counter it shares) and the mode 2 STAT pulse, and a halted CPU ignores a marked source for the first cycle (`InterruptRegisters.late`, cleared by the CPU as each cycle begins). The mode 0 STAT request is marked when it begins in the last 2 dots of its cycle, which depends on SCX, and line 0's mode 2 pulse, which comes with the line, is not (gambatte's `lyc153int_m2irq_late_retrigger_2`). In the first M-cycle it waits, `HALT` notices no request until the next one, however early it comes (`late_m0irq_halt_m0stat_scx3_2b` and `late_m0int_..`, against `_1b`, where `HALT` begins a cycle sooner). The gbmicrotest HALT ROMs and Mooneye's `intr_1_2` and `intr_2` ROMs need exactly this split.

On a CGB every request is late in this sense (`InterruptRegisters.all_late`): a halted CPU samples the flags before its M-cycle begins (SameBoy). All 83 `halt` ROMs of gambatte pass with that. So does Mooneye's `vblank_stat_intr-C`, where the mode 2 pulse of line 144 comes an M-cycle before VBlank; on a DMG only the pulse is late, and `HALT` ends for both at the same time.

`EI` uses delayed IME enable semantics, and an `EI` executed while an enable is already pending does not push it back. `DI` cancels IME and a pending enable. `RETI` restores PC from the stack and enables IME.

### Timer

Registers: DIV `0xFF04`, TIMA `0xFF05`, TMA `0xFF06`, TAC `0xFF07`.

- Internal 16-bit divider, DIV exposing its high byte, DIV reset on write.
- TAC frequency selection.
- Falling-edge-based TIMA increments, including the falling edges caused by DIV and TAC writes.
- Delayed TIMA reload after overflow, TIMA write cancellation in the cycle where TIMA reads 0, and the cycle after the reload where writes to TIMA are ignored and a write to TMA also reaches TIMA.
- Timer interrupt requests through `IF.TIMER`.

It counts the CPU's clock, so on a CGB at double speed everything here is twice as fast in real time.

### Serial

Registers: SB `0xFF01` and SC `0xFF02`. A transfer started with the internal clock (`SC = 0x81`) reports its byte to the output callback, gives the bits of `SB` away one at a time, highest first, and takes one in for each. It then clears `SC` bit 7 and requests the serial interrupt. With no link cable the bits that come in are ones, so `SB` ends as `0xFF`. The serial clock turns over on each falling edge of bit 7 of the system counter (every 256 T-cycles, at multiples of 256 of the timer divider), and the `SC` write puts it back to its beginning. Every second edge shifts a bit and the sixteenth completes the transfer, so it takes more than 3840 and up to 4096 cycles depending on where the divider is. A `DIV` write that drops bit 7 turns the clock over too. All 46 `serial` ROMs of gambatte pass with that on a CGB, and all 36 of a DMG. Writing `SC = 0x81` again restarts the transfer. With the external clock (`SC = 0x80`) the port waits for the other console's, and without a cable that never comes.

#### Link cable

`emulator_run_linked(a, b, cycles)` runs two emulators with a cable between them. The one that is behind takes the next step, so they are never more than a step apart and a run always gives the same result. The console with the internal clock swaps a bit with the other on each shift, and the 8th bit since `SC` was written ends the transfer of the one that waits, with its own interrupt.

- **Not ready.** A port with `SC` bit 7 clear keeps its `SB`, gives zeros and requests nothing. One that gets ready in the middle of a byte stays that many bits behind, as nothing on the cable says where a byte begins.
- **Both on the internal clock.** Neither listens to the other's clock. Each keeps its own time and reads ones while the other's transfer lasts.
- **`SC` written during a transfer** starts the count of 8 bits again on that side only.
- **The cable comes out**, or a ROM or a state is loaded: the rest of the bits are ones, and a port that waits goes on waiting. The count of its bits is in a save state.
- **Models and speeds** can be mixed. A port that waits takes any clock, so the CGB's fast clock works with a DMG too.

The first two rules are SameBoy's (`GB_serial_get_data_bit()` and `GB_serial_set_data_bit()`); Pan Docs only says that bit 7 has to be set. Where in an M-cycle the other console's clock falls is not fixed on hardware, and its interrupt is requested between two instructions here.

Something other than a second emulator can be at the other end: `emulator_set_link()` gives a callback the bits this console's clock shifts out, and `emulator_link_clock()` shifts a bit by the other's. The SDL front end's cable between two windows is made of these; see [Two players](#two-players). So is its printer; see [Printer](#printer).

On a CGB at double speed the clock is twice as fast. In CGB mode bit 1 of `SC` selects a fast clock, 32 times the normal one: counter bit 3, a bit every 16 T-cycles.

### PPU

The picture processing unit (`ppu.c`, `ppu_render.c`) owns VRAM, OAM, the LCD registers and the framebuffer.

- Mode state machine on the T-cycle clock: 456 dots per line, 154 lines, OAM scan (80 dots), drawing, HBlank, then VBlank on lines 144-153. Drawing lasts until the dot after the last pixel comes out of the pixel FIFO, which moves when HBlank starts: 172 dots plus `SCX mod 8`, plus, for each sprite the FIFO reaches, the 6 dots of its fetch and, for the first sprite over each tile, the `max(0, 5 - (X + SCX) mod 8)` dots the fetcher still needs for that tile (over the window its own tiles count, from the pixel it starts at; a sprite at X 0 is reached before the SCX pixels are dropped and always costs 11). This matches the Mooneye sprite timing ROM and the gbmicrotest `ppu_spritex_vs_scx` table (which shows the X 0 case). `emulator_frame_count()` counts frames at VBlank entry.
- VBlank interrupt at line 144, and the STAT interrupt with LYC, HBlank, VBlank and OAM sources ORed into one line that requests the interrupt only when it rises (STAT blocking). The OAM source is a pulse, not a level: it is high only for the last M-cycle of the line before the one it announces (including line 144), or, for line 0, from its start to dot 2, which no write can meet, so enabling it while a line is being scanned does nothing. The pulse before a line starts 2 dots before that line, at dot 454, at both speeds; that it is not at 452, with `LY`, shows only where a speed switch and back has left the PPU an odd number of dots off the CPU. `LY` reads the next line from dot 452, while the `LY = LYC` flag reads 0 for those 4 dots and is recomputed when the line starts; the flag keeps its value while the LCD is off, and only a `STAT` write moves the STAT line then.
- The DMG's STAT write glitch: for the cycle of a write to `STAT` every enable bit reads as set, so the write requests the interrupt when the PPU is in HBlank or VBlank, in a mode 2 pulse, or `LY = LYC`, and the line was low. The first line after the LCD is switched on reads as mode 0 but has had no HBlank, so it does not count as one. A CGB does not have the glitch (SameBoy; 127 more of gambatte's ROMs pass without it).
- A CGB's STAT interrupt gets a write to `STAT` or `LYC` 2 T-cycles into its M-cycle, after whatever happens on that very dot. It compares `LY` with `LYC` only on every fourth dot of a line, so a new `LYC` waits for the next one, and without the 4 dots of no match at a line's end that the flag in `STAT` shows, so an `LYC` that moves on along with `LY` does not request again. A line's mode 2 pulse lasts to its dot 2, except line 144's. HBlank ends before `LY` is compared at a new line, but blocks VBlank. All of this is measured with gambatte's ROMs (`lycEnable`, `m0enable`, `m1`, `m2enable` and `miscmstatirq`).
- A DMG's STAT interrupt has a write to `STAT` at once, and one to `LYC` 2 dots later, before anything else that happens on that dot: an old `LYC` that held the line lets go of it before an HBlank 2 dots after the write, but not before one a dot after it (`m0enable/lycdisable_ff45_3` and `.._scx3_3`). In the M-cycle in which the flag goes to 0 at a line's end, a write still finds the line as `LYC` held it, so what it enables is no new rise, and an `LYC` that moves on along with `LY` does not request again (`m2enable/late_enable_after_lycint_2`, `lycEnable/ff45_enable_weirdpoint_3`). HBlank ends before `LY` is compared at a new line, so that `LYC` can request there, but blocks VBlank, both as on a CGB (`miscmstatirq/lycwirq_trigger_m0_late_*`, `lcdirq_precedence`).
- Line 153: `LY` reads 153 only for the 4 dots at the end of line 152 and 0 from the first dot of line 153; the `LY = LYC` comparison uses 153 for 4 dots, nothing for the next 4, then 0, so `LYC = 0` raises its interrupt on line 153; `STAT` reads mode 0 in the last M-cycle of the line.
- Boot state: a cartridge starts with the PPU in VBlank at dot 398 of line 153, 58 dots before the first frame (`ppu_enter_boot_phase()`; the two dots past a whole M-cycle are the PPU's alignment to the CPU clock after the boot ROM), and with the VRAM the boot ROM leaves: the cartridge's logo in tiles 1 to 24, the (R) in tile 25 and the tile map rows at `9904` and `9924` (`ppu_load_boot_vram()`). A CGB in CGB mode starts elsewhere, see [Models](#models).
- The first line after the LCD is switched on lasts 454 dots, not 456. It starts on an M-cycle boundary, so every line after it starts 2 dots into an M-cycle, as the lines the boot ROM leaves do. HBlank begins at dot 252 of a plain line, so its interrupt falls in the same M-cycle for `SCX mod 8` 0, 1-4 and 5-7 on that first line, and for 0-2, 3-6 and 7 on every other (the gbmicrotest `int_hblank_*` and `hblank_int_scx*` ROMs). `STAT` reads mode 0 one dot before the interrupt condition, and VRAM and OAM open to the CPU on that same dot (gambatte's `vram_m3/postread_*`, `vramw_m3end/` and `oam_access/post*`, and AGE's `oam-*` and `vram-read-*`); in double speed both come on the dot of the condition. The first line after the LCD is switched on has no OAM scan and so no sprites (gambatte's `enable_display_ly0_sprites_m0stat_*`, and SameBoy). The condition does not wait for a last pixel that is held back, by a sprite at X 167 or on a CGB by `WX` 166, though mode 3 does (gambatte `10spritesPrLine_10xposA7_*`, `enable_wxA6_2x_spxA7_*`).
- Mode 3 also lasts 6 dots longer on a line where the window starts, the 6 dots its first pixel is held back. With `WX` 0 and `SCX mod 8` above 0 the window starts 1 dot later and adds 7 (the source of the mealybug `m3_window_timing_wx_0` test says so). The window takes these dots also while `LCDC` bit 0 is clear, which on a DMG, and on a CGB with a DMG game, only blanks it: AGE's `stat-mode-window` runs that way and passes on both. That such a line counts for the window's own line counter too is assumed; no ROM here shows it. A write to `LCDC`, `SCX`, `WX` or `WY` while a line is drawn changes what is left of it, so it moves the end of mode 3 too.
- `WY` is looked at only at a few moments. If the window is on and `WY` is the line's number at one of them, the window can start on every line until the frame ends, whatever `WY` becomes: dot 1 of line 0 (dot 2 on a CGB, and dot 1 for `LCDC` at double speed), and at the end of a visible line dot 450 for that line and dot 454 for the next. Besides that, `WY` is compared with the line being drawn 2 dots before the dot `WX` matches at (5 on a CGB at normal speed), for that line alone. `WX` 166 on a DMG does not start the window on its line, but the next line begins with it and loses no dots. The rules are gambatte's, and its `window/` ROMs, checked on a DMG and a CPU CGB C, show them; not shown by any ROM are the check at dot 450 and which tile a line begun by `WX` 166 starts with.
- VRAM and OAM are blocked to the CPU at slightly different dots for reads and writes (reads give `0xFF`, writes are dropped): OAM reads from dot 452 of the previous line until drawing ends, OAM writes during the scan except its last cycle and during drawing (one in the 4 dots before a line is scanned goes through on a DMG, and also copies the row it is in over the first row, whose first word is mixed bit by bit; AGE `oam-write-dmgC` shows it and SameBoy has the same rule), VRAM reads from the scan's last cycle (dot 76) through drawing, and VRAM writes during drawing only. Both are open while the LCD is off. Turning the LCD off blanks the screen and rewinds to line 0; turning it on starts line 0 in mode 0 with no OAM scan.
- On a CGB VRAM has two banks, and `VBK` picks the one behind `8000-9FFF` (see [Models](#models)). In CGB mode the renderer reads the tile attributes from bank 1 and tiles from either.
- The CGB's colours, attributes and priorities are described under [Models](#models). The fetcher reads a tile's attributes together with its number, and the FIFO carries the palette and the priority with every pixel. Palette memory and attributes are not in the log of writes below: the CPU cannot write either while a line is drawn, and a write after that draws a line still waiting for its last pixel first. `LCDC` bit 0 is in the log, so a change of the CGB's master priority during a line shows from its own pixel. Palette memory closes 2 dots after drawing starts and opens 3 dots after it ends, 1 and 2 at double speed: the only dots that pass gambatte's 52 ROMs for it.
- Scanline renderer: background with SCX/SCY wrap, both tile data addressing modes and both tile maps, window with its own line counter and WX < 7 handling, 8x8 and 8x16 sprites with flips (fetched through the FIFO: the OBJ layer turned off while a sprite waits for the fetcher drops it, and the sprite size is read separately for each byte of the sprite's row), both palettes and the behind-background flag, DMG sprite priority (lower X first, then OAM order; in CGB mode OAM order alone) and the ten-sprites-per-line limit. `emulator_framebuffer()` gives 16 bits a pixel: on a DMG a shade, 0 (lightest) to 3 (darkest); on a CGB, in either mode, RGB555 with red in bits 0-4, green in 5-9, blue in 10-14 and bit 15 zero. A channel `x` widens to 8 bits as `(x << 3) | (x >> 2)`. A new or reset machine, and one with the LCD off, shows white on both.
- A line is drawn when mode 3 ends, from a log of the register writes made during it. Pixel `x` comes out at dot `92 + SCX mod 8 + x`, plus the stall of every sprite fetched at or before it. The palettes (`BGP`, `OBP0`, `OBP1`) and the BG and OBJ enable bits of `LCDC` are those in force at the pixel's own dot: a palette write takes hold 1 dot before its M-cycle starts and glitches for that dot, reading as the old and the new value ORed (but as the new one alone for the line's first pixel, which AGE's `m3-bg-bgp` shows for `BGP` and is assumed for the others), and `LCDC` takes hold on the dot it starts. The background and the window come from one tile fetcher and an 8-pixel FIFO: each tile is read in three 2-dot steps (number, low byte, high byte) with `SCX`, `SCY` and the map and tile data selects of `LCDC` as they are at that step (a write to `LCDC`, `SCX`, `SCY`, `WX` or `WY` takes hold on the dot its M-cycle starts, and each step reads in its second dot). Tile 0 is fetched from dot 84, when the shifter starts, and pushed at dot 92. From dot 84 a pixel is thrown away at each dot until there are `SCX mod 8`, with `SCX` as it is at that dot, so a write counts while the old number is not reached (gambatte `ly0_late_scx7_*`, `scx_during_m3`). `WX` is compared once for every pixel, at the dot it gets to the FIFO's head and before a sprite there is fetched, the `8 + SCX mod 8` pixels before the first one included (so `WX` below 7 matches before a sprite at column 0 holds the first pixel back). The window starts at the pixel where `WX` equals the pixel counter plus 7 if the window enable bit is set at that dot; set only from the next dot, it starts one pixel later, and clear again at the next dot, it starts with its 6 dots but shows the background. `WX` 0 with `SCX mod 8` above 0 starts it one dot later. Starting it empties the FIFO and restarts the fetcher on window tile 0, so the window pixels come out 6 dots later and the window's own line counter advances once per start. From then on the fetcher reads window tiles in the same three steps, with the window map select in place of the background's, and a sprite over the window waits for the window tile being fetched. WX matching the pixel counter while the window is already running, at a boundary between its tiles, puts a blank pixel in and pushes the rest of the window one pixel to the right; a match with the window off, on the dot a background tile is pushed, puts a blank pixel in too if `WY` was met on this frame. The first pixel of a line reads the BG and OBJ enable bits of `LCDC` one dot later than the others. The window enable bit is read with the number of each window tile: when it is clear the fetcher goes back to the background in that same fetch, with a fresh tile, and only a new match of `WX` starts the window again. The line's sprites are picked by the OAM scan, which reads sprite n at dot 2n and goes by the sprite size of that dot (gambatte `late_sizechange*`). Each is fetched, and stalls the line, only if the OBJ layer is on (read 1 dot ahead) at every dot it waits for the fetcher and is fetched; going off during the fetch ends it there (gambatte `sprite_late_late_disable_*`). A sprite's size (`LCDC` bit 2) is read again 4 dots into its fetch for the low byte of its row and 6 dots in for the high byte.
- The dots above are those of normal speed. At a CGB's double speed an M-cycle is 2 dots and the lines start on one. The log of writes has room for 115, as many as a line can take at double speed.
- What the CPU sees of a line is a few dots off on a CGB. At normal speed most of that shows only after a switch to double speed and back, which leaves the PPU an odd number of dots off the CPU. The dots are in `cgb_view_dots` (`ppu.c`), from the gambatte ROMs named there, most of all `lcd_offset`, and for `LY` also from AGE's `lcd-align-ly-cgbBC`, which reads it on every one of these dots:

  | | Normal speed | Double speed |
  |---|---|---|
  | `LY` reads as itself AND the next | 452 and 453 | 453 |
  | `LY` reads the next line | 454 | 454 |
  | `LY` reads 0 on line 153 | 2 | 3 |
  | The `LY = LYC` flag ends, on line 153 | 454, 6 | 455, 7 |
  | `STAT` reads mode 0 on line 153 | 454 | never |
  | `STAT` reads mode 2 for the next line, mode 3 | 455, 79 | 455, 79 |
  | OAM closes for the next line to reads, to writes | 454, 454 | 455, 454 |
  | VRAM closes to reads and writes | 81 | 80 |
  | The VRAM DMA no longer finds HBlank | 455 | 455 |

  On a CGB OAM does not open for writes at the end of the scan, and at double speed `STAT` reads mode 0 from the same dot as the interrupt condition.
- The dots at which a line is drawn, above, are a DMG's. A CGB draws with these differences, taken from the pictures of a CPU CGB C by mealybug and AGE and from SameBoy, in both of its modes. The numbers are in `render_timing` (`ppu_render.c`) and `ppu_write_delay()` (`ppu.c`).
  - A write to `LCDC`, `SCX`, `SCY`, `WX` or `WY` takes hold 1 dot later than on a DMG (at double speed only one to `SCY`), and a fetch step reads in its first dot, not its second. At double speed for `SCX` and `SCY` this comes from emulators only.
  - A palette write takes hold on the dot its M-cycle starts, with no glitch before it. The first pixel of a line reads the enable bits at its own dot, like the others.
  - The fetcher takes the background's column from the pixel's column plus all of `SCX`. A DMG adds 1 more to that, except for the line's first tile, which shows when `SCX mod 8` changes during the line (AGE's `m3-bg-scx` pictures of both).
  - A sprite is fetched, and stalls the line, also with the OBJ layer off. Its size is read 2 and 4 dots into the fetch. In the scan a size that shrinks at the dot of a sprite still counts as tall for it, at normal speed.
  - A change of `LCDC` bit 4 in the dot between a tile byte's address and its data spoils the byte. From 1 to 0 it is the tile's number, if that is below `80`. From 0 to 1 it is the last byte that was read with the bit set, of a tile or a sprite, which can be from an earlier line.
- `OAM DMA` writes use `ppu_oam_dma_write()`, which ignores the access lock like the hardware does.

### OAM DMA

Writing a page number XX to `FF46` copies the 160 bytes at `XX00` into OAM, one per M-cycle; `FF46` reads back the last page. Counting the write as M-cycle 0, the CPU can still use every bus at M = 1, the transfer takes over from M = 2 and copies during M = 2 to M = 161, and everything is free again at M = 162. While it copies, `FE00-FEFF` reads `FF` to the CPU and ignores its writes; the I/O registers and high RAM stay free, which is why games run their wait loop from HRAM. Sources from `E000` up read the work RAM mirror on a DMG and `FF` on a CGB. A CGB's DMA sees the VRAM and work RAM banks the CPU has selected; a change of bank comes too late for the byte of its own M-cycle. Writing again while copying does not stop the transfer at once: it holds the bus through the two start-up cycles, in the second already that of the new page, and the new transfer begins after them. The DMA reads VRAM and writes OAM even when the PPU is using them. While the PPU draws, the DMA's VRAM address meets the PPU's on a real console, and the byte comes from another place in VRAM. The dumps of gambatte's `oamdma_src80_oambusy_dumper_1` show that: on a CPU CGB C its low address has only bits that the DMA's own has, and on a DMG all of those and some more. That is not modelled, and the DMA reads its own address here.

**Bus conflicts.** The CPU shares the bus the source is on with the DMA. An access there does not reach its address:

| Console | Source | The CPU's access to | A read gives | A write puts in OAM |
| --- | --- | --- | --- | --- |
| DMG | ROM, cartridge RAM | ROM, cartridge RAM, work RAM, echo | the byte being copied | the CPU's value |
| DMG | work RAM, `E000` up | the same | the byte being copied | the byte AND the CPU's value |
| DMG | VRAM | VRAM | the byte being copied | the CPU's value |
| CGB | ROM, cartridge RAM, `E000` up | ROM, cartridge RAM | the byte being copied | the CPU's value |
| CGB | the same | work RAM, echo | work RAM, with bit 12 of the source's address | the byte: the write goes to work RAM at that address |
| CGB | work RAM | work RAM, echo | the byte being copied | the byte |
| CGB | VRAM | VRAM | the byte being copied, and OAM gets 0 | 0 |

Everything else is free, such as work RAM with a VRAM source, or ROM on a CGB with a work RAM source. These are gambatte's rules, which its `oamdma` ROMs show on a DMG and on a CPU CGB C. SameBoy has the same buses, but other values in OAM after some writes.

**Sprites.** The PPU's scan reads the position of sprite n at dot 2n of a line, and cannot while a transfer has OAM, so the line is drawn without the sprites it came to then. The ones it had read before stay where they were, though the transfer writes over them. gambatte's `late_sp` ROMs show it on both consoles and at both speeds. In place of each sprite it cannot read, the scan takes the position it read last, which can be one from the line before: if that is on the line, the line has up to ten sprites there. While the transfer stands still, the scan finds nothing instead (SameBoy, which notes that some consoles differ).

A sprite's tile and flags are read when it is fetched, while the line is drawn. During a transfer the address is the transfer's own but for bit 0, so the fetch gets the two bytes of OAM around the one being copied: the even one is the tile and the odd one the flags. Before and after the transfer it gets the sprite's own, as they were at that dot. Hacktix's `strikethrough.gb`, whose pictures its collection checked on a DMG CPU C and on CGBs with a CPU B, C and E, shows both rules. The exact dot of the read is known only for a CGB at normal speed. Assumed are double speed, and what the scan and a fetch get when a VRAM DMA runs at the same time. That a fetch leaves its tile number as the last Y is SameBoy's.

**VRAM DMA.** On a CGB both DMAs can run at once, and this one then copies the other's bytes: see [VRAM DMA](#vram-dma).

**HALT.** The DMA stands still while the CPU is in `HALT`, from the second M-cycle of the wait: in the first it still copies a byte. It goes on with the M-cycle in which the CPU wakes. gambatte's `oamdmasrc80_halt` and `oamdma_late_halt_stat` ROMs show both ends on both consoles. In the pause of a speed switch it stands still from the start. In `STOP` without a switch it goes on, like everything else here, which is not checked.

### VRAM DMA

In CGB mode `Hdma` (`hdma.c`) copies blocks of 16 bytes from ROM, cartridge RAM or work RAM into VRAM, in the bank `VBK` selects. `HDMA1` and `HDMA2` take the source, `HDMA3` and `HDMA4` the destination, high byte first; the low 4 bits are ignored, and so are the top 3 of the destination. Both go on from where a transfer ended. Bits 0-6 of `HDMA5` are the number of blocks less one, and bit 7 chooses the kind:

- **General-purpose** (bit 7 clear): all blocks at once.
- **HBlank** (bit 7 set): one block at the start of each HBlank, so none during VBlank. A transfer started during HBlank copies its first block at once. With the LCD off, one block is copied at the start and no more, and switching the LCD off counts as the start of an HBlank. The PPU's HBlank begins for it 1 dot after the condition of the HBlank interrupt (mealybug `hdma_timing-C`).

`HDMA5` reads the blocks left less one, with bit 7 clear while an HBlank transfer is under way, and `FF` after the last block. Writing it with bit 7 clear stops an HBlank transfer, and it then reads bit 7 set and the length bits just written: SameSuite's `hdma_mode0` and `hdma_lcd_off` show that, though Pan Docs says the blocks left can be read. Writing it with bit 7 set during one only gives it a new length.

The CPU stands still while bytes move: 32 T-cycles of real time a block at either speed, so 8 or 16 M-cycles, and one M-cycle of the CPU for each transfer or HBlank (mealybug `hdma_timing-C`). Everything else goes on, the OAM DMA included, though not with its own bytes (below). The transfer falls right after the fetch of an instruction's opcode. When an interrupt is taken instead, it falls in the first M-cycle of the dispatch, before `PC` is pushed (gambatte `irq_precedence`, `hdma_vs` and `late_hdma_vs`); one that falls due later in the dispatch waits for the handler. The longest one, 128 blocks, takes 4,100 T-cycles in a single `emulator_step()`.

An HBlank transfer waits while the CPU is in `HALT`, `STOP` or the pause of a speed switch. A CPU that began to wait outside HBlank and wakes in one gets the block then; one that began during an HBlank does not (mealybug `hdma_during_halt-C`, SameBoy, gambatte).

A `STOP` that switches the speed takes two M-cycles before the pause, and a block can fall due in either (gambatte `hdma_late_*speedchange` and `hdma_transition_speedchange`):

- In the first, the `STOP` is one byte long: the byte behind it is the next instruction, read before the pause and run after it. Going to double speed the block takes no time, `HDMA5` does not count it, and the transfer ends. Going back to normal speed the block comes after the pause and the transfer goes on.
- In the second, the CPU waits already, and there is no block for that HBlank.

`HALT` takes one M-cycle, and a block that falls due in it makes the CPU wait with the next opcode already read (gambatte `hdma_late_m3halt` and `hdma_transition_*halt`). When the wait ends the block is copied, that opcode runs, even before an interrupt, and then the byte is read again and runs a second time, as in the HALT bug. If the next HBlank begins while that block's bytes move, it gets no block of its own.

The bytes go through the PPU's access lock, so those that come while it draws are lost, and the addresses still move on. A destination that runs past `9FFF` goes on at `8000`, and one that passes `FFFF` ends the transfer early. A source in VRAM or from `E000` up copies `FF`; real consoles copy what was last on the bus, which is not modelled.

**With an OAM DMA.** Both can run at once, and the OAM DMA then takes the VRAM DMA's bytes. In every M-cycle of a block OAM gets the last byte the VRAM DMA read, at the low byte of its source address: every second byte at normal speed, all of them at double speed. The OAM DMA moves on as always, so the places it comes to in that time are left out, and it ends no later. The M-cycle a transfer takes besides its blocks, which comes before them, copies as always. VRAM gets all its bytes. gambatte's `hdma_transition_oamdma_1` and `oamdmasrcC000_hdmasrc0000` show it, the second with an OAM DMA that ends in the middle of the block, and so do the dumps of OAM from a real console that come with its `oamdmasrc*_gdmasrc*_oamdumper` ROMs, at both speeds. A byte whose low address is `A0` or more goes to the memory behind OAM, at `FEA0-FEFF`, as the dumps with `gdmalen13` in their name show at normal speed; at double speed it is assumed. What becomes of the block that a switch to double speed copies in no time is not known; here OAM gets none of it.

### Joypad

`FF00` (P1) selects the direction keys (bit 4 low) or the buttons (bit 5 low) and reads the selected group in bits 0-3, where 0 means pressed; bits 6-7 read 1. The front end reports the held set with `emulator_set_buttons()` using the `EMULATOR_BUTTON_*` bits. A key pressed in a selected group, or a group selected while a key is held, pulls a line low and requests the joypad interrupt, which also ends `STOP`. Because input can end `STOP` at any time, `STOP` is never reported as stalled.

### APU

The audio processing unit (`apu.c`) has the four channels (two pulse channels, the first with a frequency sweep, a wave channel and a noise channel), each with a length counter, envelopes on all but the wave channel, and the mixer with `NR50` and `NR51`. The 512 Hz frame sequencer is clocked by the falling edge of bit 12 of the timer's divider, so writing `DIV` clocks it as on hardware. On a CGB at double speed it is bit 13, so the sequencer keeps its rate. If that bit is set at the end of the M-cycle that switches the APU on, the first tick does nothing and step 0 comes with the second (SameBoy, gambatte and SameSuite), on both consoles. Registers read with their unused bits set, powering off (`NR52` bit 7) clears them and ignores writes except to the length counters, which survive on the DMG, and wave RAM stays accessible. The DMG's quirks are modelled: the extra length clock when a length counter is enabled before a step that does not clock lengths, the counter reloading one short on a trigger, the sweep's negate and overflow rules, and wave RAM, which while the channel plays can only be read or written in the cycle the channel fetches a sample (it reads `0xFF` otherwise) and is damaged by a retrigger just as it fetches.

The sweep calculates an M-cycle after the sequencer's tick: `NR52` still shows the channel on right after the tick that ends it, and writing `NR10` before the tick stops the calculation (gambatte's `ch1_init_reset_sweep_counter_timing_nr52_*` ROMs, with a shift of 0, on both consoles; SameBoy waits an M-cycle more for each shift, which is not modelled). A trigger holds the sweep for a while, and a sweep step in that time does not count: on a DMG the one in the M-cycle of the write, on a CGB the one in the next M-cycle too (`ch1_init_reset_sweep_counter_timing_4` and `_10`; `_1` and `_7` show that the step an M-cycle later counts). SameBoy holds it as long, but for the CPU CGB D. In double speed no ROM shows it, and it is taken to last as many of the APU's T-cycles.

A trigger makes the first period of the envelope one longer when the sequencer's next step is step 7, the one that clocks envelopes (Pan Docs). Step 6 counts as over for a trigger in the same M-cycle, on both consoles (gambatte's `ch2_init_reset_env_counter_timing_11` and `_13` to `_15`).

An envelope that would go past 15 or below 0 stops until the next trigger. Writing `NR12`, `NR22` or `NR42` while the channel plays changes its volume at once ("zombie mode"):

1. If the old period was 0 and the envelope has not stopped, the volume goes up by 1. Otherwise, if the envelope was counting down, it goes up by 2.
2. If the direction changes, the volume becomes 16 less that.
3. Only the low 4 bits stay, so 15 goes to 0.

So writing `08` over a value that ends in 8 moves the volume up by 1, which Pan Docs says works on every console tested. The rule is Pan Docs' for its CGB-02 and CGB-04, and SameBoy has the same up to the CPU CGB C. No ROM here checks it on a CPU CGB C: SameSuite's `channel_*_nrx2_glitch`, `channel_1_volume` and `channel_2_volume` go by the CPU CGB E, where the rule is another, so they fail here. On a DMG it rests on SameBoy alone, but for the `08`. SameBoy says that writing a value that ends in 0 has no fixed result on a DMG, so here that leaves the volume as it is.

With a period of 0 the envelope still counts, to 8, and changes nothing. A new period written before the first step 6 of such a count clocks the envelope at the sequencer's next step, whichever it is, or at the one after if the divider's bit is already set. SameSuite's `channel_1_nrx2_speed_change` and `channel_2_nrx2_speed_change` show it on a CPU CGB D and E, and pass. SameBoy has it on every console, which is all there is for a CPU CGB C and a DMG.

A pulse channel that was off starts 8 T-cycles after the trigger and one that was playing 4, less the APU's phase, which is always 3 at normal speed. A trigger does not move the duty step, which only switching the APU off resets, and the step a channel starts in from off puts out 0. gambatte's `ch1_duty*` and `ch2_init_pos` ROMs show the start from off on both consoles; the 4 is SameBoy's. The waveform is read as the duty step moves and the level kept until the next step, so a duty written meanwhile waits, even through a write to the envelope and a trigger. The volume does not wait. gambatte's `ch1_duty0_to_duty3_pos3` and `_pos3_2` ROMs show it on both consoles, where SameBoy has it on a DMG only. The boot ROM's note still plays when the cartridge starts, and its place in the waveform is the one that suits the `ch1_init_pos` ROMs of each console.

A CGB's APU, in both modes, differs in four things:

- While the wave channel plays, wave RAM can be read and written at any time. Whatever the address, the CPU gets the byte being played.
- A retrigger does not damage wave RAM.
- Powering off clears the length counters too, and writes to them are ignored until it is on again.
- `PCM12` (`FF76`) and `PCM34` (`FF77`) give the digital output of the channels now, 0 to 15: channels 1 and 3 in the low nibble, 2 and 4 in the high one. A channel that is off gives 0. `NR50` and `NR51` do not change them.

The sources are Pan Docs, Blargg's `cgb_sound` ROMs, and Mooneye's `boot_hwio-C` and `unused_hwio-C` for `PCM12` and `PCM34` being there in compatibility mode. Where the revisions differ the APU follows the CPU CGB C: the extra length clock is the DMG's, not the simpler rule of a CPU CGB B and older (Pan Docs' CGB-02), with which `cgb_sound` fails.

The channels advance in whole M-cycles, so an edge that falls inside an M-cycle takes effect on the next. `apu_mix()` gives the plain mix of the four DACs; the core does not high-pass filter it, which the SDL front end does with the hardware's capacitor constants.

The host's side is a separate module, `AudioOutput` (`audio_output.c`): the sample rate, the resampling, which averages the mix over each output frame, and the queue of finished frames. All it uses of the APU is `apu_mix()`, which it reads each M-cycle just before the APU steps, so the APU holds only hardware state. A rate of 0, the default, mixes and produces nothing. Resetting the machine drops the queued frames and keeps the rate.

### Save states

`emulator_save_state()` writes the whole machine to a file and `emulator_load_state()` goes on from it, in the same ROM and on the same model. The SDL front end saves and loads one with `F5` and `F8` (see [Play](#play)); the command-line program does not use them.

- A state can be made between any two instructions: in the middle of a line, an OAM DMA, a serial transfer, HALT or STOP.
- Loading is all or nothing. A missing, unreadable, damaged or cut-short file, another format version, another ROM and another model are refused with a status of their own kind (`EMULATOR_NO_SAVE_FILE`, `EMULATOR_ERROR_SAVE_IO`, `EMULATOR_ERROR_STATE_INVALID`, `EMULATOR_ERROR_STATE_WRONG_ROM`, `EMULATOR_ERROR_STATE_WRONG_MODEL`), and the machine is as it was. The fields are also checked one by one, so a crafted file with a good checksum cannot give an index, count or timer the code does not expect.
- **The model is part of the machine.** A state made on a DMG is not loaded on a CGB, nor the other way round. The status says so, since the file is good: starting the game on the other model loads it.
- Saving goes through the same temporary file and rename as a battery save.
- **The held buttons and the tilt belong to the host** and are not saved. After a load the buttons held now are held, and one that was not down in the saved machine counts as a new press.
- **Queued sound is dropped** by a load, since the machine that made it is gone. The audio rate stays, and resampling starts a new sample.
- **The measured rumble is dropped** too: the next `emulator_take_rumble()` covers only time after the load. Whether the motor is on is part of the state.
- **Cartridge RAM goes back too.** A state holds the RAM (or EEPROM) and the MBC3 or HuC3 clock, so loading an old one undoes later in-game saves, and a front end that then writes the battery save replaces the newer `.sav` with the old contents. That is what going back means, and leaving the RAM out would give the game a save that does not match its memory; a front end that saves on its own can copy the `.sav` before a load. The clock goes on from the saved time and does not catch up on the time since, unlike after `emulator_load_battery()`.
- **What is at the other end of the cable** is not part of the console. A printer goes on from where it is; see [Printer](#printer).
- Not saved either: the serial and link callbacks, a pending `emulator_stop()`, and what follows from the ROM.

Each component has one `*_sync_state()` function next to its other code, which passes its fields through a `StateIo` (`include/state_io.h`). The same list of calls saves and loads, so the two directions cannot disagree. `emulator_sync_state()` puts them together, and `src/emulator_state.c` adds the header and the file.

#### File format, version 20

Everything is little-endian with no padding. Booleans are one byte, 0 or 1. The size depends only on the cartridge: 97,245 bytes plus the mapper registers and the RAM.

| Header | Bytes |
| --- | --- |
| `47 42 53 54 41 54 45 1A` (`GBSTATE`, `1A`) | 8 |
| Format version, 20 | 4 |
| ROM size in bytes | 8 |
| CRC-32 of the ROM | 4 |
| Model: 0 a DMG, 1 a CGB in compatibility mode, 2 a CGB in CGB mode | 1 |
| CRC-32 of everything after the header | 4 |

Version 1 had no model byte, versions 1 and 2 had one byte a pixel, versions 1 to 3 had one bank of VRAM, two of work RAM and none of the CGB's registers, versions 1 to 4 had no palette memory and none of its registers, versions 1 to 5 had no speed switch and a log of 32 writes, versions 1 to 6 had no VRAM DMA, version 7 (and 6) had a log of 230 writes, versions 1 to 7 had no `unsigned_tile_byte`, versions 1 to 8 had no `oam_extra`, versions 1 to 9 had none of the OAM scan's two fields, versions 1 to 10 had no `window_reached`, `window_carried` or logged `WY`, versions 1 to 11 had no `tick_waiting`, versions 1 to 12 had no `silent` or `phase`, though version 12 had `ticks_late` in the place of `phase`, versions 1 to 13 had no `opcode_fetched` or `fetched_opcode`, versions 1 to 14 had no `lyc_match` or `lyc_waiting`, versions 1 to 15 had no `hblank_interrupt_dot`, versions 1 to 16 had the whole bits left of a serial transfer (`bits_remaining`) in the place of `edges_remaining` and, before `ly153_stage`, a `hblank_late`, and versions 1 to 17 had, from version 13 on, a `silent` for the first step of a pulse channel in the place of `duty_high`, and versions 1 to 18 had no `infrared_led` on a HuC1 and no `tone_armed` or `tone_requested` on a HuC3, and versions 1 to 19 had no `last_position` or OAM DMA log. Every model saves all banks and registers, so that the size does not depend on it. A bank number above what the machine can select (0 outside CGB mode) is refused, and so are `bcps` and `ocps` with bit 6 set or, on a DMG, not 0, `opri` above 1 or, outside CGB mode, not 0, `unsigned_tile_byte` or a byte of `oam_extra` on a DMG if not 0, `doubled`, `armed` or bit 1 of `sc` set outside CGB mode, a `speed_switch_wait` above 32,769 or without `halted` or outside CGB mode, an `opcode_fetched` outside CGB mode, a `write_count` above 115, a `window_carried` on a CGB, a `lyc_waiting` or a `lyc_match` unlike `lyc_flag` on a DMG, a `hblank_interrupt_dot` after `drawing_end_dot`, a `phase` above 3 or, outside CGB mode, not 3, a `tick_waiting` with an even `phase`, outside CGB mode or with the APU off, a `duty_high` on the wave or noise channel, a `scanned_sprites` above 40, an `oam_hold_count` above 188, an MBC7 with a `phase` other than idle while `cs` is low or `busy_cycles` is not 0, `busy_cycles` above 67,109, more `bits` than the phase takes or a `command` with more bits than were taken, and a VRAM DMA with an address that is not a multiple of 16, a `length` above 127, a general-purpose request during an HBlank transfer or, outside CGB mode, anything but what a new machine has.

The components follow in this order. Names are the fields of the structs in `include/`, one byte each unless a size is given.

| Component | Bytes | Fields |
| --- | --- | --- |
| Cycle counter | 8 | `cycles` (8) |
| CPU | 25 | `a` `f` `b` `c` `d` `e` `h` `l`, `sp` (2), `pc` (2), `halted`, `halt_bug`, `stopped`, `ime`, `ime_enable_delay`, `step_status`, `fault_pc` (2), `fault_opcode`, `speed_switch_wait` (2), `opcode_fetched`, `fetched_opcode` |
| Interrupts | 3 | `interrupt_flag`, `interrupt_enable`, `late` |
| Timer | 10 | `divider` (2), `tima`, `tma`, `tac`, `reload_pending`, `reload_delay`, `reload_hold`, `falling_edges` (2) |
| Serial | 4 | `sb`, `sc`, `transferring`, `edges_remaining` |
| Joypad | 2 | `select`, `lines` |
| DMA | 6 | `register_value`, `copying`, `active_page`, `copied`, `startup`, `active_page` again |
| APU | 43 | `registers` (23), `wave_ram` (16), `powered`, `frame_step` (0-7, or 9 when the next tick does nothing), `phase`, `tick_waiting` |
| 4 × channel | 20 each | `enabled`, `length` (2), `timer` (4), `position`, `volume`, `envelope_timer` (0 when it has stopped, 10 or 11 when the sequencer's next step or the one after clocks it), `lfsr` (2), `shadow_frequency` (2), `sweep_timer` (0 with the sweep enabled when it calculates in the next M-cycle), `sweep_enabled`, `sweep_negated`, `wave_buffer`, `wave_just_read`, `duty_high` |
| PPU registers | 44 | `lcdc`, `stat`, `scy`, `scx`, `ly`, `lyc`, `bgp`, `obp0`, `obp1`, `wy`, `wx`, `mode`, `line_dot` (2), `window_line`, `stat_line`, `lyc_flag`, `drawing_end_dot` (2), `lyc_flag_over`, `pre_draw`, `lcd_on_line`, `render_pending`, `oam_pulse`, `ly153_stage`, `frames` (8), `vbk`, `bcps`, `ocps`, `opri`, `unsigned_tile_byte`, `window_reached`, `window_carried`, `lyc_match`, `lyc_waiting`, `hblank_interrupt_dot` (2) |
| PPU write log | 469 | `line_registers` (8), `write_count`, 115 × (`dot` (2), `reg`, `value`) |
| PPU memory | 62,859 | `vram` (16,384: bank 0, then 1), `oam` (160), `oam_extra` (24), `sprite_positions` (80: Y and X of each sprite as the scan read them), `scanned_sprites`, `last_position` (2), `bg_palettes` (64), `obj_palettes` (64), `framebuffer` (46,080: 23,040 pixels of 2 bytes, a shade 0-3 on a DMG, RGB555 up to `7FFF` on a CGB) |
| PPU OAM DMA log | 753 | `oam_hold_count`, 188 × (`dot` (2), `index`, `before`) |
| Memory | 32,900 | `svbk`, `ff72`, `ff73`, `ff74`, `ff75`, `wram` (32,768: banks 0 to 7), `hram` (127) |
| Speed switch | 2 | `doubled`, `armed` |
| VRAM DMA | 8 | `source` (2), `destination` (2), `length`, `hblank_transfer`, `request` (0 none, 1 a block, 2 general-purpose), `in_hblank` |
| Mapper: none | 0 | |
| Mapper: MBC1 | 4 | `ram_enabled`, `bank_low`, `bank_high`, `banking_mode` |
| Mapper: MBC2 | 2 | `ram_enabled`, `rom_bank` |
| Mapper: MBC3 | 22 | `ram_and_clock_enabled`, `rom_bank`, `select`, `latch_write`, `subsecond_cycles` (4), then `live` and `latched`: `seconds`, `minutes`, `hours`, `days` (2), `halted`, `day_carry` |
| Mapper: MBC5 | 4 | `ram_enabled`, `rom_bank` (2), `ram_bank` (with a rumble motor, its bit 3 is the motor) |
| Mapper: MBC7 | 23 | `enabled_low`, `enabled_high`, `rom_bank`, `latched`, `x` (2), `y` (2), then the EEPROM: `cs`, `clk`, `di`, `data_out`, `write_enabled`, `phase` (0 idle, 1 command, 2 data, 3 read, 4 complete, 5 done), `bits`, `command` (2), `data` (2), `busy_cycles` (4) |
| Mapper: HuC1 | 4 | `infrared_selected`, `rom_bank`, `ram_bank`, `infrared_led` |
| Mapper: HuC3 | 268 | `select`, `rom_bank`, `ram_bank`, `command`, `answer` (0-15), `index`, `minute_cycles` (4), `tone_armed`, `tone_requested`, `memory` (256 half-bytes, one to a byte; `07` is 0 or 1) |
| Cartridge RAM | its size (an MBC7's EEPROM: 256) | |

The sprites of a line are not in the list: the renderer picks them again from `sprite_positions`, OAM and the OAM DMA log each time it runs a line, and keeps nothing between two calls but `unsigned_tile_byte`, which a CGB's fetcher can show again on a later line.

A change to any of this needs a new `STATE_VERSION`. A value that was refused before and now has a meaning, as `frame_step` 9 and `envelope_timer` 10 and 11 did, does not: older files still load. Nor does a new mapper, whose games had no files, as MBC7, HuC1 and HuC3 were. Files in another version are refused; a later version that wants to read this one can branch on the version in the header.

## Memory Map Currently Used

```text
0000-7FFF   Cartridge ROM (writes program the mapper)
A000-BFFF   Cartridge RAM
C000-DFFF   Work RAM (CGB: D000-DFFF is the bank in SVBK)
8000-9FFF   Video RAM (CGB: the bank in VBK)
E000-FDFF   Echo of C000-DDFF
FE00-FE9F   OAM (sprite attributes)
FEA0-FEFF   24 bytes behind OAM (CGB); reads 00 on a DMG
FF01-FF02   Serial
FF00        Joypad (P1)
FF04-FF07   Timer registers
FF10-FF26   Sound registers (NR10-NR52)
FF30-FF3F   Wave RAM
FF40-FF45   LCD registers (LCDC, STAT, SCY, SCX, LY, LYC)
FF46        OAM DMA
FF47-FF4B   LCD palettes and window (BGP, OBP0, OBP1, WY, WX)
FF4D        CPU speed switch, KEY1 (CGB)
FF4F        Video RAM bank, VBK (CGB)
FF51-FF55   Video RAM DMA, HDMA1 to HDMA5 (CGB)
FF68-FF6B   Palette memory: BCPS, BCPD, OCPS, OCPD (CGB)
FF6C        Sprite priority mode, OPRI (CGB)
FF70        Work RAM bank, SVBK (CGB)
FF72-FF75   Undocumented registers (CGB)
FF76-FF77   Sound channels' digital output, PCM12 and PCM34 (CGB)
FF0F        Interrupt Flag (IF)
FF80-FFFE   High RAM
FFFF        Interrupt Enable (IE)
```

The constants live in `include/memory_map.h`. Other regions are currently unimplemented and read `0xFF`.

## Project Layout

```text
include/                Module headers (public API is emulator.h)
src/main.c              CLI entry point
frontend/sdl_main.c      SDL2 front end: window, keyboard, frame pacing
frontend/link.c         Link cable, infrared light or 4-player adapter between copies of the front end, over TCP
frontend/dmg07.c        The 4-player adapter's protocol and clock
frontend/printer.c      Game Boy Printer at the end of the link cable
frontend/prints.c       What it prints, as PNG files
src/emulator.c          Emulator composition, lifecycle, run loop, tick handler
src/emulator_boot_cgb.c What the CGB's boot ROM leaves, with the source of each value
src/emulator_link.c     Link cable: one end of it, and two emulators in one process
src/boot_palettes.c     The boot ROM's palettes for DMG games, by title
src/emulator_state.c    Save states: the file, its checks and the order of the components
src/emulator_internal.h Private Emulator definition
include/hardware.h      Which console the machine is, and in which mode
src/cpu.c               CPU step, M-cycle timing, stack, interrupt dispatch
src/cpu_ops.c           Unprefixed opcode decoder
src/cpu_cb.c            CB-prefixed opcode decoder
src/cpu_alu.c           ALU, rotate/shift, DAA, 16-bit arithmetic
src/cpu_internal.h      Private CPU helpers shared by the cpu_*.c files
src/bus.c               Address routing
src/interrupts.c        IF/IE registers and interrupt requests
src/memory.c            WRAM, HRAM, SVBK and the CGB's undocumented registers
src/cartridge.c         ROM/RAM ownership, loading, header parsing, mapper dispatch
src/state_io.c          The reader and writer of save states, and CRC-32
src/atomic_file.c       Whole-file writes that keep the old file if they fail
src/cartridge_save.c    Battery saves: the RAM dump and the mapper's extra state
src/mapper.h            MapperOps: the seam between Cartridge and a mapper
src/mapper_rom_only.c   ROM-only mapper
src/mapper_mbc1.c       MBC1 mapper
src/mapper_mbc2.c       MBC2 mapper
src/mapper_mbc3.c       MBC3 mapper and real-time clock
src/mapper_mbc5.c       MBC5 mapper
src/mapper_mbc7.c       MBC7 mapper: tilt sensor and serial EEPROM
src/mapper_huc1.c       HuC1 mapper
src/mapper_huc3.c       HuC3 mapper, its microcontroller's commands and clock
src/timer.c             Timer implementation
src/speed.c             The CGB's speed switch, KEY1
src/serial.c            Serial port
src/ppu.c               PPU state machine, registers, interrupts, VRAM, OAM and palette access
src/ppu_render.c        PPU scanline renderer
src/dma.c               OAM DMA
src/hdma.c              The CGB's VRAM DMA, HDMA1 to HDMA5
src/joypad.c            Joypad register and interrupt
src/apu.c               Sound channels, frame sequencer and mixer
src/audio_output.c      Resampling to the host's rate and the sample queue
tools/rom_test.c        Headless test ROM runner (serial text, Mooneye registers, cartridge RAM, gbmicrotest verdict)
tools/screen_test.c     Runs a ROM and compares the LCD picture with a reference PNG
tools/png_read.c        The small PNG reader screen_test uses
tools/png_write.c       The uncompressed PNG writer of frame_dump and the printer
tools/mooneye.sh        Downloads the Mooneye suite and runs the ROMs for a DMG or a CGB against its known failures
tools/testroms.sh       Downloads the test ROM collection and runs a suite against its known failures
tools/frame_dump.c      Runs a ROM and saves the LCD picture as a PNG
tests/                  Unit and integration tests
roms/                   Local test ROMs
opcodes.json            Opcode reference data, used by test_opcode_timing
makefile                Build and test rules
```

## Requirements

- GCC 14 or newer builds with `-std=c23`. Older GCC, such as 13 on Ubuntu 24.04, is detected by the Makefile and builds with `-std=c2x`. Clang works with `make CC=clang`.
- GNU Make (`mingw32-make` from MSYS2 UCRT64 on Windows). On Windows, `windres` (part of MSYS2's binutils) links `windows/utf8.manifest` into every program, so file names are UTF-8 there as on Linux and macOS (Windows 10 1903 or newer; older versions fall back to the ANSI code page).
- A POSIX-like shell for the Makefile recipes.
- SDL2 and pkg-config, only for the optional front end (`libsdl2-dev` on Debian and Ubuntu, `mingw-w64-ucrt-x86_64-SDL2` in MSYS2 UCRT64). The core, the tests and the other tools do not need them.

The Makefile enables strict diagnostics: `-Wall -Wextra -Wpedantic -Werror -fanalyzer -Wconversion -Wsign-conversion -Wshadow -Wformat=2 -Wundef -Wcast-qual -Wcast-align -Wwrite-strings -Wstrict-prototypes -Wmissing-prototypes`.

## Build

```sh
make
```

This builds the `gameboy` executable. Objects and the core library `libgbcore.a` go to `build/`. Every test and tool links against that library.

Objects from one platform cannot be reused on another, so when the same checkout is built from both Windows and WSL, give each its own directory. Building under `/tmp` in WSL is also much faster than under `/mnt/c`:

```sh
make BUILD=/tmp/gb-build test
```

Build with AddressSanitizer and UndefinedBehaviorSanitizer (needs a compiler with the sanitizer runtime, which MinGW lacks) in a directory of its own:

```sh
make SANITIZE=1 BUILD=/tmp/gb-san test rom-test
```

## Run

### Play

The SDL front end shows the picture in a window, turns the keyboard and game controllers into buttons and runs at the real frame rate (about 59.7 frames per second):

```sh
make sdl
./build/gameboy-sdl "roms/Tetris.gb"
```

| Key | Controller | Button |
|---|---|---|
| Arrow keys | D-pad or left stick | D-pad |
| `Z` | Right face button | A |
| `X` | Lower face button | B |
| `Enter` | Start | Start |
| Right `Shift` or `Backspace` | Back | Select |
| `Tab` (held) | Right shoulder | Fast-forward |
| `I` `J` `K` `L` | Left stick | Tilt up, left, down, right (MBC7 only) |
| `P` | | Pause or resume |
| `F5` | | Save state |
| `F8` | | Load state |
| `Esc` | | Quit |

Controller buttons are mapped by where they are, as on a Game Boy, whatever letters are printed on them. A controller can be plugged in or removed at any time. Keyboard and controllers work side by side, and opposite directions held together are ignored, since a real D-pad cannot make them.

A game with a tilt sensor (Kirby Tilt 'n' Tumble, Command Master) is played by tilting the console. A key leans it by 30 degrees (0.5 g). The left stick leans it as far as it is pushed, up to 90 degrees (1 g), and is not the D-pad in such a game; the controller's own D-pad still is. In every other game the tilt keys do nothing.

The motor of a rumble cartridge shakes every controller that has one, as strongly as the game pulsed it during the frame (averaged over all of them while fast-forwarding). It stops while the game is paused or out of focus, when another game is dropped on the window and at the end.

Options: `--scale N` (window size as a multiple of 160x144, default 4), `--gray` (grayscale instead of the classic green; it has no effect on a Game Boy Color, which has its own colours) and `--frames N` (exit after N frames, used for smoke tests; with `SDL_VIDEODRIVER=dummy` it needs no display), `--no-save`, `--mute` `--model auto|dmg|cgb` (the console, for every game of the session, default `auto`; see [Models](#models)), `--palette NAME` (the colours of a DMG game on a Game Boy Color, as if buttons were held while it boots: `up`, `down`, `left` or `right`, alone or with `+a` or `+b`, such as `up+a` or `left+b`, or `auto`, the default, for the colours by title; for every game of the session, no effect on a DMG or a CGB game; see [Models](#models)), `--link-listen` or `--link-connect` (a link cable; see [Two players](#two-players)), `--infrared-listen` or `--infrared-connect` (see [Infrared](#infrared)), `--dmg07-listen` or `--dmg07-connect` (see [Four players](#four-players)), or `--printer` instead of a cable (see [Printer](#printer)). The window can be resized; the picture keeps its shape and grows in whole steps, so every pixel is the same size, with a border around it. On Windows displays scaled above 100% the window size is in scaled points, so it keeps its size on the screen and the picture stays sharp. `P` pauses and resumes, and the game also pauses while the window is out of focus and resumes when it is back; the title says so. While paused the machine stands still, the sound queue is held rather than drained, and battery saves go on. Sound plays through SDL's audio queue at 48 kHz, and the machine is paced by how much is queued, so picture and sound stay together; without an audio device it says so and paces by the clock. Fast-forward runs at up to four times the normal speed and plays the sound of one frame in four, so it does not fall behind. A cartridge with a battery keeps its RAM (and its clock) in a `.sav` file next to the ROM, with the same name: it is loaded at start, written every 30 seconds and when the program ends. `--no-save` turns that off.

`F5` saves the whole machine and `F8` goes back to it, also while paused. Every game has one [save state](#save-states), a `.state` file next to the ROM with the same name, which the next `F5` replaces. A load brings back the cartridge RAM of that moment too, and the battery save takes it on. So that in-game saves made since are not lost, the battery is written before a load, and the first load since the game was started keeps that `.sav` as `.sav.bak`, replacing an older one; later loads leave it alone. To go back to it, quit and rename it to `.sav`. If the battery cannot be written, the state is not loaded; if the `.sav` cannot be moved, the battery is no longer saved, so that the file stays as it is. `--no-save` leaves all battery files alone, and save states still work.

The ROM can also be dropped on the window: started without one (as a double click does), the window waits for a drop, and a ROM dropped while a game runs replaces it after the old game's save is written. Errors go to stderr and to a message box, since on Windows the front end is a GUI program with no console.

### Two players

Two copies of the front end can be joined by a link cable. One listens on a port and the other connects to it, in any order:

```sh
./build/gameboy-sdl "roms/Tetris.gb" --link-listen 5000
```

```sh
./build/gameboy-sdl "roms/Tetris 2.gb" --link-connect 5000
```

The title says `(linked)` once they have found each other. If one goes away the other goes on alone, and the cable is back when it returns. Two copies of the same game need two ROM files with different names, as above: the `.sav` and `.state` files take the ROM's name, and two windows on one file would write over each other's saves.

`--link-listen 5000` takes connections from this computer only (`127.0.0.1`). `--link-listen ADDRESS:PORT` listens on another of its addresses, and `--link-connect HOST:PORT` connects to another computer. There is no password and no encryption, so do that only on a network you trust. Only IPv4 is supported.

While a cable option is given the game does not pause when its window loses the focus, since one of the two always has none; each window still takes keys only while it has the focus. While linked:

- Fast-forward does nothing, and a pause (`P`) holds both games. The other window goes on reading its events.
- `F5` and `F8` work, but `F8` takes only one of the two games back, which the games may not expect. A byte on its way at that moment is lost.
- A partner that is silent for 10 seconds counts as gone. On Windows, holding the title bar or leaving a message box open for that long is silence too.

**How the two are kept together.** Each console counts T-cycles from the moment they are linked, and promises the other a time before which it will not end a transfer. Neither runs past the other's promise. A transfer takes at least 1,920 T-cycles in double speed and 3,840 otherwise, so a promise can always be 1,920 ahead: both run at the same time and are never further apart than about half a millisecond, or one transfer during a transfer. The console that starts a transfer stops before the first bit and sends the byte with the time the transfer ends. The other runs up to that time, swaps the byte and answers, and the first goes on with the bits it will get. So a byte is there before the game can look at it, however slow the network is; a slow network slows the games down, and never gives them a wrong byte.

What this costs and leaves out:

- Each byte takes a message there and back, and each frame some 40 waits at most. Between two windows on one computer that keeps the full speed with the usual clock, also when one transfer follows another. About 470 bytes a frame on the CGB's fast clock, as many as a game could send at all, ran at half the speed. Over a network the delay of each byte counts: at 17 bytes a frame and 1 ms there and back that is all of the frame's time.
- The other game's byte is taken as a whole at the end of the transfer. One that changes `SB` or `SC` in the middle of it, or stops a transfer it has started, does not get the odd bits a real cable would give.
- A transfer on the fast clock is shorter than a promise, so the other game may see it up to 1,920 T-cycles late. The two then count on from there, so the time a game leaves the other to get ready is never cut short.

### Infrared

Two HuC1 cartridges can see each other's light instead of being joined by a cable:

```sh
./build/gameboy-sdl "roms/Game.gb" --infrared-listen 5000
./build/gameboy-sdl "roms/Game 2.gb" --infrared-connect 5000
```

Addresses, pausing, save states and the warning about the network are those of [the cable](#two-players), and the two are kept together in the same way. Each change of light is sent with its time and seen 1,920 T-cycles (0.46 ms) after it, so pulses keep their length, to within an instruction, however slow the network is. A game that expects an answer to its light sooner than twice that would not get it. No game has been tried.

### Four players

Up to four copies can share a 4-player adapter (DMG-07). The one that listens is player 1 and has the adapter; the others get the numbers 2 to 4 in the order in which they connect:

```sh
./build/gameboy-sdl "roms/Game.gb" --dmg07-listen 5000
./build/gameboy-sdl "roms/Game 2.gb" --dmg07-connect 5000
./build/gameboy-sdl "roms/Game 3.gb" --dmg07-connect 5000
./build/gameboy-sdl "roms/Game 4.gb" --dmg07-connect 5000
```

Addresses, save states and the warning about the network are those of [the cable](#two-players). Every copy needs a ROM file of its own, or its battery save is shared. A pause of one holds them all.

The adapter clocks all consoles together, whether their games are ready or not, with the times that Pan Docs gives and the rate the game asks for. Each byte waits for all the answers to the one before, so it costs a round trip to the slowest player: a transmission can need 16 in a frame, which is fine on one computer and a good local network and slows the games down on anything slower. That player 1 alone sets the rate and the size, and that the first packet of a transmission holds zeros, are assumptions.

### Printer

`--printer` puts a Game Boy Printer at the end of the link cable, for the games that print (the Game Boy Camera is not supported):

```sh
./build/gameboy-sdl "roms/Pokemon Crystal.gbc" --printer
```

There is one port, so it does not go together with `--link-listen` or `--link-connect`. Print from the game as usual. The picture is saved as a grayscale PNG file, 160 pixels wide, next to the ROM: `Pokemon Crystal-print-001.png`, then `002` and so on. A file that is there is never written over. Each one is named on stderr, and the title says `(printed)` for three seconds. If a file cannot be written that is said once, and the game goes on.

- **Long pictures.** The printer's memory holds 200 lines, so games print longer pictures in parts and ask for no margin between them. Parts become one file when the game asks for no margin after the one and none before the next; a margin on either side ends the file. A part without a margin after it therefore waits for the next, which stderr says, and is saved at the latest when another game is dropped on the window or the program ends. A piece of paper longer than 24,000 lines is cut.
- **Time.** The file is there as soon as the game gives the command. The game then waits until the paper would be out (5/6 of a second for 16 lines), in emulated time: `Tab` shortens it.
- **Save states.** The printer is not the console's, so a state does not have it, and a load does not stop a print nor take one back. A game that goes back to before a print prints again, into a new file. In the middle of a packet the printer drops it, and the game sees an error or a printer that does not answer, as with a cable pulled out, and has to try again.

`frontend/printer.c` is the printer: bits in, bits out and pictures, without SDL or files. `frontend/prints.c` joins the pictures and writes the files. Both are part of the front end, not of the core, like the cable in `link.c`: a printer is not a part of the console, and it needs nothing of it but `emulator_set_link()` and `emulator_cycles()`. The core did not change for it.

**The protocol** is that of Pan Docs: packets of `88 33`, a command, a compression flag, a length, data and a checksum, answered with `81` and a status. All four commands are there (initialise, print, data, status), and compressed data. `frontend/printer.h` gives the source of each rule and says what is assumed. The sources do not agree on everything, and none of this was compared with a real printer here:

- The status is `08` with data in the memory, `06` while it prints and `04` after (Pan Docs, SameBoy). Bits 4 to 7 (battery, paper and so on), about which the sources disagree, are never set.
- 16 lines take 5/6 of a second (Furrtek's measurement; SameBoy takes 2.4 times as long). The time the margins take is not known and left out.
- After 250 ms of silence the memory is empty and a packet cut short is forgotten (Furrtek). Pan Docs says 100 ms, but Pokémon Crystal seems to wait 6 frames between packets (its disassembly counts to 6), a little more than that.
- More data than fits is dropped (SameBoy, mGBA), and bit 2, "image data full", says so, which is assumed.
- The palette `00` prints as the usual `E4`: three games send it (R. Boichot), and that they expect a picture is assumed.

### Command line

Pass a ROM path to the executable. Bytes the ROM sends over the serial port are printed to standard output:

```sh
./gameboy "roms/06-ld r,r.gb"
```

```text
06-ld r,r


Passed
```

Without a limit the emulator runs until it is interrupted or the CPU stalls. Use `-c` to stop after a number of T-cycles:

```sh
./gameboy roms/cpu_instrs.gb -c 250000000
```

`--model auto|dmg|cgb` chooses the console (default `auto`; see [Models](#models)). `rom_test` and `screen_test` take it too, but default to `dmg`:

```sh
./gameboy roms/cpu_instrs.gb -c 250000000 --model cgb
```

Save the screen after a number of frames as a PNG (default 60 frames, 3x scale), for a ROM that draws something:

```sh
make build/frame_dump
./build/frame_dump roms/dmg-acid2.gb acid2.png 30
```

`frame_dump` takes `--model` too, and defaults to `auto`. A DMG gives a grayscale PNG, a CGB an RGB one; an output name not ending in `.png` gives the raw picture, one shade a byte on a DMG and three bytes (red, green, blue) a pixel on a CGB.

While the LCD is off no frame is drawn, and a frame's length of time counts as one, as with the front end's `--frames`.

Hold buttons by frame number to get past title screens (a button is held from the first frame up to, but not including, the second):

```sh
./build/frame_dump roms/Tetris.gb game.png 1100 3 --press start@400-405 --press start@480-485
```

## Tests

Run the unit and integration tests:

```sh
make test
```

`make check` runs the unit tests and the test ROMs below. Tests are always built with assertions enabled (`-UNDEBUG`). The default build uses `-O2`; pass `OPT=-O0` for a debugging build.

GitHub Actions (`.github/workflows/ci.yml`) runs `make check` on every push to `main` and every pull request, with gcc and clang, each with and without `SANITIZE=1`. It also does so on Windows with MSYS2, and joins two copies of the front end with the link cable there. A change to nothing but Markdown files and `LICENSE` runs none of it.

Each `tests/test_*.c` file is built and run automatically. Run a single one with `make build/tests/test_timer` (`.exe` suffix on Windows) and execute it from the repository root, since tests read `opcodes.json` and `roms/`.

The test suite includes:

- `test_opcode_timing`: every one of the 512 opcodes against `opcodes.json` for cycle count and byte length, plus the ordering of bus accesses and ticks within an instruction.
- `test_cpu_alu`: flags and results for ALU, rotate/shift, CB, stack, and 16-bit arithmetic instructions, using known reference values.
- `test_cpu_alu_exhaustive`: every 8-bit ALU, INC/DEC, rotate/shift and DAA input (plus ADD HL and SP+e8 samples) against an independent model; DAA is checked against decimal arithmetic on BCD operands.
- `test_cpu`, `test_cpu_instructions`: register and memory wiring of INC/DEC and LD, jumps, and control behavior.
- `test_interrupts`, `test_emulator_interrupts`: priority, service, HALT wake-up, EI, DI, RETI, and Timer-to-CPU service.
- `test_cpu_edge_cases`: the cases the Mooneye ROMs found, as unit tests: an `EI` while an enable is pending, HALT waking with no extra cycle, the HALT bug, a late request waking a halted CPU a cycle later, the M-cycles in which a dispatch pushes PC, also into an OAM DMA, a dispatch whose push lands on `IE`, the same interrupt requested again in each M-cycle of a dispatch, and the `IF`/`IE` register bits.
- `test_timer_reload`: the M-cycles after a TIMA overflow, where TIMA reads 0, is reloaded, and then ignores writes while a TMA write also reaches it.
- `test_emulator_boot_state`: what a ROM sees at its entry point, checked with real programs: the divider the boot ROM leaves (DIV reads 0xAB), the I/O registers, and the logo in VRAM.
- `test_boot_palettes`: the palettes of a DMG game on a CGB by its title: sums of one title and of several, fourth letters that match none, licensee codes, a CGB game, and that the tables stay within each other; also the choice by buttons: all 256 masks, a game that is not Nintendo's, a DMG and a CGB game left as they are, and the setting across loads and save states. Titles are made up or short names; expected colours are from the disassembly.
- `test_emulator_model`: which console `emulator_set_model()` gives each kind of ROM and when, and what a program finds after the CGB's boot ROM in both modes: the CPU registers (with the title sum of Nintendo's games), `P1`, `DIV`, `DMA`, wave RAM, the logo, palette memory, the note channel 1 still plays, and the bank, palette, sound and undocumented registers.
- `test_cgb_banks`: on all three machines, the VRAM and work RAM banks through the CPU's accesses, echo RAM and OAM DMA, what the bank and undocumented registers read before and after writes, the memory behind OAM and when it is closed, and that a reset clears every bank.
- `test_cgb_colors`: on all three machines, what the palette registers and `OPRI` read, palette memory through its index, closed while the PPU draws and locked outside CGB mode, every tile attribute on the background and the window, the shades and colours a DMG game gets, `LCDC` bit 0, the eight cases of background and sprite priority, the sprites' palettes, banks and order, and writes during and right after a line. Expected pixels are worked out by hand.
- `test_cgb_speed`: `KEY1` on all three machines, and the speed switch in both directions step by step: its length, `DIV` and `TIMA` after it (the values of the AGE test ROMs), a held button, a waiting interrupt, one that ends the pause, the OAM DMA, what its `DIV` reset counts, and the sequencer's late ticks. Then what keeps its rate and what doubles: the CPU, the timer, frames and budgets, serial with both clocks, sound, the MBC3 clock and the APU's sequencer; the dots at which `LY` and the mode 2 interrupt come before a line at both speeds; and a write log filled by a line at double speed.
- `test_cgb_timing`: the dots at which a CGB differs from a DMG, each on both sides of its limit and most on both consoles: when writes to the PPU's registers take hold during a line, what the fetchers do that a DMG's do not, when palette memory is closed at both speeds, what the CPU reads of `LY` and `STAT` and when OAM and VRAM are open around each change of a line, the `STAT` write, when the STAT interrupt gets a write to `STAT` or `LYC`, and `HALT` noticing a request an M-cycle later. For a DMG also the writes to `STAT` and `LYC` around a line's end and before HBlank, and the first M-cycle of a `HALT`.
- `test_cgb_hdma`: the VRAM DMA through programs on the whole machine: what `HDMA1` to `HDMA5` read on all three machines, both kinds of transfer from every source, banks, wrapping and overflow, VRAM locked by the PPU, how long each holds the CPU at both speeds and what goes on meanwhile, what an OAM DMA leaves in OAM and behind it when it runs, begins or ends during a transfer, the dot a block starts at, starting and stopping at the last moment, the LCD going off and on, `HALT`, `STOP` and interrupts, a block that falls due as the speed changes or as a `HALT` begins, and that budgets, frames and sound hold with the longest transfer. Expected values come from Pan Docs and from the mealybug, SameSuite and gambatte test ROMs.
- `test_main`: the command-line program's `--model` and `-c`, and that its warning about a ROM that needs a Game Boy Color is only for a DMG.
- `test_timer`, `test_emulator_timer`: registers, frequencies, falling edges, overflow reload, and IF requests.
- `test_serial`: register masks and the CGB's fast clock, transfer timing, `SB` bit by bit, restart, and the callback. Also the transfer's alignment to the system counter, checked for several divider phases including the boot ROM's.
- `test_emulator_link`: two emulators joined by a cable: both directions bit by bit, the M-cycle and the interrupt each side ends with, a partner that is not ready or gets ready late, both on the internal clock, `SC` written during a transfer, the cable coming out, a reset and a loaded state, and the time a transfer has left. Then two small games swap 200 bytes on all 36 pairs of a DMG and a CGB with each clock and speed.
- `test_dmg07`: the 4-player adapter by itself: a session of two players byte by byte as in Pan Docs' tables, and how long its packets take.
- `test_link`: the front end's cable over loopback, without SDL: the same games on five pairs, how far apart the consoles get, a pause, a partner that leaves, returns or comes first, states loaded while linked, and one side against a bare socket: wrong, cut and random messages, silence, a flood, and that no call waits longer than it may; short pulses of infrared light, which all arrive; and four consoles at the 4-player adapter through a whole session, with one that says nothing, stops or leaves, and callers that are no players.
- `test_cartridge`, `test_cartridge_mbc1`: loading, transactional replacement, ROM and RAM banking, and rejection of unsupported types.
- `test_cartridge_mbc2`: the ROM bank and RAM enable registers selected by address bit 8, and the 4-bit built-in RAM with its echo.
- `test_cartridge_mbc5`: 9-bit ROM banking up to 512 banks including bank 0, wrapping to the ROM size, and RAM banking up to 128 KiB. On rumble cartridges, bit 3 of the bank register driving the motor and not the bank, the share of time it was on, and how it is saved.
- `test_emulator_rumble`: which cartridges `emulator_has_rumble()` reports, the share of time the motor was on for a program that leaves it on and one that pulses it, and what a loaded or refused state does to both.
- `test_cartridge_mbc7`: ROM banking, both enables, every register address, the tilt in g and the latch, and the EEPROM pin by pin: every word, all commands, writes that are not allowed, how long it is busy, reads of several words, commands cut short at every length, and the battery save byte for byte.
- `test_emulator_tilt`: a program sees the tilt that `emulator_set_tilt()` reports, which stays through a loaded state but not a loaded ROM, and which other cartridges ignore.
- `test_cartridge_huc1`: 6-bit ROM banking including bank 0, RAM banking, that no value disables the RAM, both ends of the infrared port, and the battery save.
- `test_cartridge_huc3`: 7-bit ROM banking including bank 0, RAM banking, what each value of the select register shows and whether it can be written, the bits the registers share, every command and which memory it can write, the clock's minutes and days with their carries, when setting it is allowed, the tone and the alarm with their switches, mGBA's battery footer byte for byte, the clock catching up, and footers with impossible contents.
- `test_cartridge_save`: which cartridges have a battery, the RAM dump and the clock footer byte for byte, failed loads that change nothing, a save that waits out a brief lock on the old file (Windows), and the clock catching up for the time the console was off (including the day counter wrapping and a halted clock).
- `test_cartridge_types`: the mapper, RAM size, battery flag or rejection for each of the 256 header type bytes.
- `test_emulator_cgb`: which ROMs `emulator_requires_cgb()` reports, including one too short to have the flag, and that a failed load keeps the previous answer.
- `test_emulator_battery`: a program writes cartridge RAM, the emulator saves it, and a fresh emulator loads it and a second program reads it back.
- `test_utf8_paths`: a ROM, a battery save and a save state named with characters outside the Windows ANSI code pages load and save through UTF-8 paths. The files are made and checked by their real names, through the UTF-16 API on Windows.
- `test_save_state`: a machine saved and loaded into another emulator goes on exactly as the original (picture, sound, cycles and a second state, byte for byte), for ROMs in `roms/`, for each mapper, with other banks selected, with palettes set, in STOP, during a speed switch and after it, during both kinds of VRAM DMA, and after every instruction of programs that keep DMA, serial, the timer, HALT, `EI` and the LCD switch busy. Also what a load does with buttons, sound and battery RAM, the documented layout, and every kind of refusal, another model among them, with a file cut at every length.
- `test_state_coverage`: no byte of the `Emulator` struct is missing from a save state unless it is padding or on a list of fields left out on purpose, so a new field fails the test until someone decides. Needs GCC, and says so when it is skipped.
- `test_state_corruption`: damaged state files with a correct checksum, from a fixed seed, are refused or give a machine that runs and can be saved again. A value just past each limit is refused, field by field, and of all values for the model only the machine's own is loaded.
- `test_cartridge_mbc3`: MBC3 ROM and RAM banking up to 2 MiB, and the clock latch, halt, rollover, day carry and seconds-write behaviour.
- `test_ppu`: line and frame timing, the mode order, VBlank and STAT interrupts (including STAT blocking), LY = LYC, VRAM and OAM access rules, and LCD on/off. Also the dot-level windows when VRAM and OAM can be read and written, `LY` advancing at dot 452 with the `LY = LYC` flag lagging, the mode 3 length with `SCX` and sprites, the LCD-on first line, and the M-cycle of the HBlank interrupt on it and on the next. Also the mode 2 pulse, the STAT write glitch, line 153, the boot phase, the half of the M-cycle each request falls in, and the window's effect on the mode 3 length. Also the dots the CPU sees in steps of 2, at a CGB's double speed. Also the OAM bug's write, read and read-with-increment corruptions, worked out bit by bit, which row an access in each M-cycle of the scan hits, and that nothing outside the scan is hit, except the first row by a write in the last M-cycle before a line.
- `test_ppu_render`: backgrounds, scrolling and wrap, both tile addressing modes and maps, window, palettes, sprites (flips, priority, 8x16, the ten-per-line limit); expected pixels are worked out by hand from the tile bytes. Also palette and `LCDC` writes during a line (the dot where they take hold and the one-dot ORed glitch), the delay a sprite adds to its pixels, the pixel values on each console and the white screen after a reset and with the LCD off, the sprite fetch rules (the X 0 cost, the size read per byte, the OBJ layer read while a sprite waits), the stall of a sprite over the window, and the VRAM the boot ROM leaves.
- `test_ppu_window`: on a DMG and on a CGB at both speeds, the dots `WY` is met at and that it is met once a frame, writes to `WX`, `WY`, `SCX` and the window enable bit just in time and a dot too late, each with the length of mode 3 it gives, the sprite size written during the scan, the OBJ layer switched off during a fetch, the HBlank interrupt when the last pixel is held back, the window switched off while it starts, `STAT` with `LCDC` bit 0 clear for each `SCX mod 8` and 16 values of `WX` (the table of AGE's `stat-mode-window`), `WX` 166, and a DMG line with more than 32 writes.
- `test_dma`: what OAM DMA copies and from where (ROM, VRAM, the work RAM mirror), one byte per M-cycle after a two-cycle start-up, that VRAM answers it while the PPU draws, which bus the CPU loses for a work RAM source and for a VRAM source, and restarts. For every bus of a DMG and of a CGB in both modes, what a conflicting read gives, and where a write goes and what it leaves in OAM; and a bank changed during a transfer. For sprites 0, 1, 2, 17 and 39, at both speeds, whether the PPU's scan finds them when a transfer begins or ends at each M-cycle of it, is restarted or stands still. Also that a byte of the VRAM DMA goes to its place in OAM for one M-cycle only.
- `test_apu`: the register read masks and boot values, power on and off, status and DAC rules, the frame sequencer's length and sweep steps (including a DIV write clocking it), the sweep calculating an M-cycle after its step and held by a trigger, the envelope started just before its step, what writing `NRx2` does to the volume of a channel that plays or is off, before and after the envelope stopped, and when a period written over 0 first clocks it, on both consoles, the length quirks, the first tick skipped after a power on, the noise generator, and the wave RAM access rules and retrigger damage. Then what a CGB does otherwise, in both modes, and `PCM12` and `PCM34` for each channel. Then how late a pulse channel starts, at both speeds, its silent first step, a new duty that waits for the next step, and what a speed switch does to the APU's phase; expected values come from the documented hardware behaviour, not from the code.
- `test_audio_output`: the mixed output as output frames (duty cycles, envelope, wave volume, panning, NR50, a DAC that is off), the resampling, the sample queue and its overflow, and a reset that keeps the rate.
- `test_emulator_audio`: a program plays a note and the frames come out of `emulator_take_audio()` at the requested rate, which survives loading a ROM while the queued frames do not.
- `test_joypad`: the P1 groups and active-low lines, which bit each key lands on, and when the joypad interrupt fires.
- `test_emulator_input_dma`: real programs through the whole machine that poll the joypad, wake from `STOP` on a button, start a DMA from a routine in high RAM, and wait in `HALT` during one, on a DMG and on a CGB.
- `test_emulator_oam_bug`: programs that run one instruction with an address in `FE00-FEFF` during the OAM scan and send OAM over the serial port. The shape of the damage tells what each instruction does: `INC rr`, `DEC rr` and stores one write, a load one read, `LD A,[HL+]`/`[HL-]` a read with increment, `POP` that and a read, `PUSH` three writes, and nothing when only the value after the increment is in range. On a CGB nothing is damaged.
- `test_acid2`: runs `roms/dmg-acid2.gb` and compares the picture with the reference screenshot pixel by pixel (`tests/data/dmg-acid2-reference.txt`, from the dmg-acid2 repository, MIT licence).
- `test_memory_bus`: Memory and Bus boundaries, echo RAM, and what work RAM holds at power on.
- `test_emulator`, `test_emulator_run`: cycle budgets, stall detection, fault reporting, and serial output through the whole machine.
- `test_frame_dump`: `frame_dump` stops after the frames asked for and holds buttons in the right ones, with the LCD on and off.
- `test_sdl_input`: the keys and controllers of the SDL front end, with made-up events: which button each gives, how sources combine, fast-forward, what a pause and a lost focus let go of, and the tilt, which only a cartridge with the sensor gets. Built only where SDL2 is installed.
- `test_sdl_state`: the save state keys of the SDL front end, driven through its loop with scripted key events: a load puts the machine back, the newest battery save stays in `.sav.bak`, and what happens with no state, a damaged one, `--no-save`, a pause, or a file that cannot be written or moved. Built only where SDL2 is installed.
- `test_printer`: the printer alone, bit by bit: the statuses of a print in the order Pan Docs gives, the picture and its palettes, the time it takes, paper fed without a print, compression, wrong checksums, runs and lengths that do not fit, a full memory, packets cut short, silences, a console whose time jumps, and random input.
- `test_prints`: its files: which pictures become one, names and numbers, nothing written over, failures, endless paper, and the PNG writer, byte for byte and in color.
- `test_emulator_printer`: a small game that prints twice through the serial port, on a DMG and on a CGB with each clock and speed: the answers it reads, the picture and the time. Also no printer, and a state loaded during a print.
- `test_sdl_printer`: the front end with such games: one file or two, the title, `--printer` with a cable option, another game dropped before the last part, loaded states and a file that cannot be written. Built only where SDL2 is installed.
- `test_sdl_link`: two copies of the program, linked, whose games swap 200 bytes and leave them in their battery saves, on a DMG and on a CGB with the fast clock; and in one window's loop what the cable does to the focus, fast-forward, pause and title, and that a silent partner does not stop its events. Built only where SDL2 is installed, and skipped on Windows.
- `test_sdl_model`: the whole SDL front end run for a frame on each model, and whether the window title and stderr say that the game needs a Game Boy Color; also the colours it turns a DMG's and a CGB's picture into, the names `--palette` takes, and that its choice reaches the first game and a dropped one. Built only where SDL2 is installed.
- `test_sdl_rumble` (with SDL2): what the front end tells made-up controllers: once a frame, over all frames of fast-forward, and stopped on pause, focus loss, another game, a removed controller, before a message box and at the end.

### Test ROMs

```sh
make rom-test
```

Runs Blargg's 11 individual `cpu_instrs` ROMs, the combined `cpu_instrs.gb`, `mem_timing.gb` and the 12 `dmg_sound` ROMs (`roms/dmg_sound/`) headless under a cycle budget. A ROM passes when it prints `Passed` over the serial port. The sound ROMs only print on screen; they also leave their result in cartridge RAM, which `rom_test` reads back through the battery save. All of them pass.

`roms/dmg-acid2.gb` reports through the screen, not the serial port, so `test_acid2` checks it instead.

Run the Mooneye test suite (the ROMs that apply to a DMG; it is downloaded once into the ignored `roms/mooneye/`, from a fixed release checked against a SHA-256):

```sh
make mooneye
```

Mooneye ROMs report through the serial port as six bytes: the Fibonacci numbers `3 5 8 13 21 34` for a pass, or `0x42` six times for a failure; `rom_test` recognises both that and Blargg's text. All 94 pass. Any ROM known to fail would be listed in `tools/mooneye-expected-failures.txt`, which is empty now: `make mooneye` fails only for a ROM that is not on the list and reports listed ROMs that now pass. CI runs it.

The suite's ROMs for a Game Boy Color run on that model:

```sh
make mooneye-cgb
```

These are the ROMs without a model suffix and those with `C`, `cgb` or `cgbABCDE`, from the suite's `misc` directory too. All 86 pass; `tools/mooneye-cgb-expected-failures.txt` is where a failure would be listed. CI runs this as well.

Every suite names its model, so that none depends on the default: `mooneye-cgb`, `mealybug-cgb`, `cgb-acid2`, `blargg-cgb`, `mealybug-dma`, `strikethrough-cgb` and `age-cgb` run on a CGB, and `rom-test` and all the others on a DMG.

To run one ROM with a custom budget:

```sh
make build/rom_test
./build/rom_test roms/mem_timing.gb 10000000
```

Eleven more suites come from the [Game Boy test ROM collection](https://github.com/c-sp/game-boy-test-roms) (MIT licence), downloaded once from a fixed release into the ignored `roms/testroms/`, checked against a SHA-256 (`tools/testroms.sh`). They use test ROMs that were checked on real hardware, and each has a list of known failures that works like Mooneye's, in `tools/<suite>-expected-failures.txt`:

```sh
make microtest   # gbmicrotest: 480 of 513 pass
make mealybug    # mealybug tearoom PPU tests: 24 of 24 pass
make mealybug-cgb  # the same, pictures of a CPU CGB C: 27 of 27 pass
make blargg      # halt_bug, instr_timing, mem_timing-2, oam_bug: 4 of 4 pass
make cgb-acid2   # cgb-acid2, and dmg-acid2 on a CGB: 2 of 2 pass
make blargg-cgb  # interrupt_time and cgb_sound on a CGB: 2 of 2 pass
make mealybug-dma  # the VRAM DMA on a CGB: 2 of 2 pass
make strikethrough  # sprites during an OAM DMA on a DMG: 1 of 1 passes
make strikethrough-cgb  # the same on a CGB: 1 of 1 passes
make age         # the AGE test ROMs on a DMG: 14 of 14 pass
make age-cgb     # the AGE test ROMs on a CGB: 35 of 35 pass
```

`microtest` runs the gbmicrotest ROMs, which leave a verdict in high RAM (`FF82`, with the value measured and the value expected in `FF80` and `FF81`; `rom_test --microtest` prints them next to a failure). 31 of the 33 failures are visual ROMs that never write a verdict, `halt_op_dupe_delay` expects a placeholder (`DIV = 0x55`) that no DMG can produce, and `stat_write_glitch_l154_d` expects `IF` without the request of a VBlank it has let pass, which its siblings clear first. So none of them is known to be a fault of the emulator. `mealybug` and `blargg` run `screen_test`, which runs a ROM until it executes `LD B,B` (or for a number of frames) and compares the LCD picture with the screenshot of a real DMG, pixel for pixel, each reference pixel taken as the nearest DMG shade (`oam_bug-dmg.png` has a little capture noise on its last line); `--dump` saves the picture it got, one shade (0-3) a byte. With `--model cgb` it compares every channel of the colours exactly, and `--dump` writes three bytes (red, green, blue) a pixel. All 24 mealybug DMG tests and all 4 Blargg screens pass.

`mealybug-cgb` runs the ROMs that have a picture of a CPU CGB C with `--model cgb`. They have no CGB flag, so they show compatibility mode.

`cgb-acid2` runs the two acid2 ROMs with `--model cgb`: `cgb-acid2` checks attributes, palettes and priorities in CGB mode, and `dmg-acid2` checks the colours of compatibility mode. `blargg-cgb` runs Blargg's `interrupt_time`, which times an interrupt at normal and at double speed, and `cgb_sound`, whose twelve tests include the CGB's own sound rules. `mealybug-dma` runs `hdma_timing-C` and `hdma_during_halt-C`, which send their own verdict over the serial port, so `rom_test` runs them.

`strikethrough` and `strikethrough-cgb` run Hacktix's ROM of that name, which draws a line while an OAM DMA runs, and compare it with its picture of each console.

`age` and `age-cgb` run the AGE test ROMs that were verified on a DMG CPU C and on a CPU CGB C; the file names list the chip revisions, and `ncm` stands for a CGB running a game without CGB support. Most of them execute `LD B,B` when they are finished and leave the verdict in the registers (`3 5 8 13 21 34` in `B`, `C`, `D`, `E`, `H` and `L` for a pass), which `rom_test --registers` reads; the `m3-bg` ROMs are compared with their pictures by `screen_test`. All of them pass; a failure would be listed in `tools/age-expected-failures.txt` or `tools/age-cgb-expected-failures.txt`.

## Coverage and Limitations

- The PPU draws a line when mode 3 ends from a log of the register writes made during it: the background, window and sprites come through a tile fetcher and pixel FIFO, and the mode 3 length is what that run takes, with no correction. Two alignments are measured, not derived: the 2 dots the first line after LCD on is short, and the 1 dot by which `STAT` reads mode 0 before the HBlank interrupt condition. gbmicrotest allows no other whole number of dots for either, but its ROMs that show the second all have the OBJ layer on, so with the layer off it is an assumption. Most register reads fall on a fetcher step's own dot, but a few read dots are still fitted to the mealybug pictures: `WX` (compared 1 dot early), the sprite size and OBJ enable reads of a sprite fetch, and the first pixel's late BG and OBJ enable read; `WX` 0 with `SCX mod 8` above 0 starting the window 1 dot later is taken from the test's own source. No ROM in the suites measures two things about the window: how long a sprite over it stalls the line (the window's tiles are used, as Pan Docs describes) and that going back to the background when it is disabled costs no dots. The OAM bug follows the Pan Docs corruption patterns; which row an access hits (the one the scan reads in the next M-cycle) is fitted to Blargg's `4-scanline_timing`. Of Blargg's single `oam_bug` ROMs, `7-timing_effect` prints more than its 8 KiB text buffer holds, overwrites its own code and restarts; the combined `oam_bug.gb`, which the suite runs, passes that test. All 24 mealybug tests pass; 2 gbmicrotest ROMs give a verdict that differs, `stat_write_glitch_l154_d` and `halt_op_dupe_delay`, and neither can pass on a DMG (see `tools/microtest-expected-failures.txt`).
- CGB support is so far the choice of the model, the state its boot ROM leaves, the memory banks, the undocumented registers, the colours, double speed, the VRAM DMA and the sound; see [Models](#models). The collection's cgb-acid-hell, which no suite runs, matches its picture too. The PPU is that of a CPU CGB C: other revisions differ in some of the dots (mealybug has other pictures for a CPU CGB D). All 3,154 of gambatte's ROMs checked on a CPU CGB C pass, and all 1,740 checked on a DMG. Unless said otherwise, everything here is about the DMG.
- Audio advances in whole M-cycles, and the core's output is unfiltered (the front end applies the high-pass filter). Not modelled: what a write that ends in 0 to `NR12`, `NR22` or `NR42` does to the volume on a DMG, where it varies (SameBoy); and, on a CGB, the wrong value a CPU CGB C can give for `PCM12` or `PCM34` when it is read as a channel's output changes, and what a CPU CGB C does with writes to `NR10` and `NR43` (SameBoy). All 161 gambatte sound ROMs checked on a CPU CGB C pass, and all 139 checked on a DMG.
- The 4-player adapter has only been tried with programs of its tests, not with a game; see [Four players](#four-players). Infrared joins only two HuC1 cartridges. Between two windows the bytes are exact and some of the timing inside a transfer is not; see [Two players](#two-players). On Windows it has run only between programs on one computer, in the CI.
- The [printer](#printer) follows the documentation and other emulators. No commercial game has printed on it here, and it was not compared with a real one. The exposure does not change the picture, and the margins, whose length no source gives, are not in it. Several sheets are one file. It takes any clock, where a real one is said to lose bits above about 20 kbit/s (Furrtek), and prints without the empty data packet that Pan Docs asks for.
- Only ROM-only, MBC1, MBC2, MBC3, MBC5, MBC7, HuC1 and HuC3 cartridges. Others (MBC6, the camera and so on) are rejected at load time.
- No MBC7 game or test ROM has been run: the mapper is checked against its documentation only. Not modelled: the noise in a sample when the CPU is in `HALT` within about 1.2 ms of the latch (Pan Docs). Command Master is reported to have an EEPROM of twice the size (a 93LC66). Nothing in the header says so, and like SameBoy and mGBA this gives it the 93LC56's 256 bytes, so its upper half would mirror the lower one.
- HuC1 and HuC3: infrared works between two HuC1 cartridges only; the ports of a HuC3 and of a CGB never see any light. Of a HuC3, the tone is always 250 ms of 880 Hz, since how the choices in `26` sound is not known, and takes no time where the real chip keeps the game waiting; every command is finished at once. The alarm plays the same tone if it falls due while the game runs, with a 1 in `07` and an odd number in `5F`; that `07` holds it back is read from its name in the research, not tested. None of the memory that a real one changes does (a repeating alarm's next day, `00`-`06`), and the microcontroller's own notes in `08`-`0F` and `16`-`1F` read 0. The answer 1 to every command of the kind `6x` is mGBA's (only the status request's is known), and that setting the time starts the minute again is gambatte's. No HuC1 or HuC3 game has been run: the mappers are checked by their tests only.
- Rumble goes to game controllers through SDL, with one strength for both of a controller's motors, updated once a frame; a real motor takes time to spin up and down, which is not modelled. It has not been tried with a real controller.
- Work RAM of a DMG starts as the boot ROM leaves it, untouched: 256-byte pages of `00` and of `FF` by turns, the other way round in every second 2 KiB. That is the pattern of gambatte's dump of one console, without the 2% of its bits that differ. Its ROMs `oamdma_srcFE00_readFE00` and `oamdma_srcFE00_busyread0000`, `busyreadA000` and `busyreadC000` copy pages they never wrote and need it. Other consoles can hold something else. High RAM, and all RAM of a CGB, start at 0, which is not what a console has.
- On a DMG, register power-on values are the post-boot ones for the CPU registers, the divider (DIV reads 0xAB at the entry point), `P1` (0xCF), `IF` (0xE1) and the sound registers; most other I/O registers start at zero, and the unused bits of some registers other than `IF`, `TAC`, `P1`, `SC` and `STAT` read as zero rather than one.
- Timing beyond what the Blargg, Mooneye, gbmicrotest and mealybug ROMs cover is unvalidated. Sub-M-cycle phases (which dot of a cycle an event falls in) are modelled only where those ROMs needed them: the late and boot-phase rules above.

Passing the tests above does not imply complete Game Boy hardware compatibility.

## Development Direction

1. Where the OAM DMA's bytes come from when it reads VRAM while the PPU draws; see [OAM DMA](#oam-dma).
