#include <bus.h>
#include <hdma.h>
#include <ppu.h>

/*
 * Sources, by the names used below:
 *
 *   Pan Docs   gbdev.io/pandocs, "VRAM DMA Transfers"
 *   SameSuite  github.com/LIJI32/SameSuite, dma: gbc_dma_cont, gdma_addr_mask,
 *              hdma_lcd_off and hdma_mode0
 *   mealybug   mealybug tearoom's dma/hdma_timing-C and hdma_during_halt-C,
 *              checked on real consoles
 *   SameBoy    the emulator, Core/memory.c, display.c and sm83_cpu.c
 *   gambatte   the emulator, libgambatte/src/memory.cpp, and its test ROMs in
 *              hwtests/dma, checked on a CPU CGB C
 */
enum {
    ADDRESS_LOW_BITS = 0xF0,
    HDMA5_HBLANK = 0x80,
    HDMA5_IDLE = 0x80,
    HDMA5_LENGTH_BITS = 0x7F,
    HDMA_ABSENT = 0xFF
};

/* A copy ends on HDMA5 = FF, which it also reads after the boot ROM (Pan
 * Docs). Where the boot ROM's own copies leave the addresses is not modelled. */
void hdma_init(
    Hdma *hdma,
    Bus *bus,
    Ppu *ppu,
    const HardwareMode *hardware
)
{
    hdma->source = 0;
    hdma->destination = 0;
    hdma->length = HDMA5_LENGTH_BITS;
    hdma->hblank_transfer = false;
    hdma->request = HDMA_REQUEST_NONE;
    hdma->in_hblank = false;
    hdma->bus = bus;
    hdma->ppu = ppu;
    hdma->hardware = hardware;
}

/*
 * The addresses are write-only and read FF (Pan Docs, gambatte ff51_bits to
 * ff54_bits). HDMA5 has the blocks left less one, and bit 7 is clear while a
 * transfer is under way. Nothing reads it during a general-purpose one.
 */
uint8_t hdma_read(const Hdma *hdma, uint16_t address)
{
    if (!hardware_in_cgb_mode(*hdma->hardware) ||
        address != HDMA_CONTROL_ADDRESS) {
        return HDMA_ABSENT;
    }

    return (uint8_t)((hdma->hblank_transfer ? 0 : HDMA5_IDLE) | hdma->length);
}

/*
 * The length is taken from every write, also from the one that stops an HBlank
 * transfer: SameSuite's hdma_mode0 reads 02, writes 00 and then reads 80
 * (SameBoy and gambatte agree). Pan Docs says that the blocks left can be read
 * then, which this contradicts.
 *
 * With an HBlank transfer under way, bit 7 set gives it the new length and does
 * not copy a block in an HBlank that already had one (gambatte; SameBoy copies
 * one).
 */
static void hdma_write_control(Hdma *hdma, uint8_t value)
{
    bool hblank = (value & HDMA5_HBLANK) != 0;

    hdma->length = value & HDMA5_LENGTH_BITS;

    if (!hblank && !hdma->hblank_transfer) {
        hdma->request = HDMA_REQUEST_GENERAL;
    }

    hdma->hblank_transfer = hblank;
}

void hdma_write(Hdma *hdma, uint16_t address, uint8_t value)
{
    if (!hardware_in_cgb_mode(*hdma->hardware)) {
        return;
    }

    uint16_t high = (uint16_t)(value << 8);
    uint16_t low = value & ADDRESS_LOW_BITS;

    switch (address) {
        case HDMA_SOURCE_HIGH_ADDRESS:
            hdma->source = (uint16_t)(high | (hdma->source & 0x00FF));
            break;

        case HDMA_SOURCE_LOW_ADDRESS:
            hdma->source = (uint16_t)((hdma->source & 0xFF00) | low);
            break;

        case HDMA_DESTINATION_HIGH_ADDRESS:
            hdma->destination =
                (uint16_t)(high | (hdma->destination & 0x00FF));
            break;

        case HDMA_DESTINATION_LOW_ADDRESS:
            hdma->destination =
                (uint16_t)((hdma->destination & 0xFF00) | low);
            break;

        case HDMA_CONTROL_ADDRESS:
            hdma_write_control(hdma, value);
            break;

        default:
            break;
    }
}

/*
 * A block is copied when "a transfer is under way and this is HBlank" becomes
 * true. That one rule gives what the sources say case by case: a block at each
 * HBlank, one at once for a transfer started in HBlank or with the LCD off,
 * which counts as HBlank (Pan Docs, SameSuite), and one when the LCD is
 * switched off (SameBoy, gambatte).
 *
 * It is not called while the CPU waits, so what it saw last stands. A CPU that
 * goes into HALT outside HBlank and wakes in one gets the block then, and one
 * that went in during an HBlank and wakes in a later one does not (SameBoy and
 * gambatte, which both note the mode as HALT begins).
 */
void hdma_step(Hdma *hdma)
{
    bool in_hblank = hdma->hblank_transfer && ppu_hblank_for_dma(hdma->ppu);

    if (in_hblank && !hdma->in_hblank) {
        hdma->request = HDMA_REQUEST_BLOCK;
    }

    hdma->in_hblank = in_hblank;
}

/*
 * The bytes go through the PPU like the CPU's own: into the bank in VBK, and
 * nowhere while the PPU draws (Pan Docs, gambatte; SameBoy writes both banks
 * then).
 */
void hdma_copy(Hdma *hdma, unsigned count)
{
    for (unsigned i = 0; i < count; i++) {
        uint16_t offset = hdma->destination & (PPU_VRAM_SIZE - 1);

        ppu_write(hdma->ppu, (uint16_t)(PPU_VRAM_START + offset),
                  bus_vram_dma_read(hdma->bus, hdma->source));
        hdma->source++;
        hdma->destination++;
    }
}

/*
 * The transfer ends with its last block, which leaves 7F as the length, or when
 * the destination overflows (Pan Docs), which leaves the blocks not copied
 * (SameBoy, gambatte). An HBlank transfer stopped by the very instruction in
 * which its block was asked for still copies that one (gambatte).
 *
 * An HBlank that began while the bytes moved gets no block. That takes a block
 * copied outside HBlank, so one that a HALT held back: gambatte's
 * hdma_transition_*halt_late_unhalt_scx1_1, and _2, where the HBlank begins
 * right after them and does get one.
 */
bool hdma_finish_block(Hdma *hdma)
{
    bool last = hdma->length == 0 || hdma->destination == 0;
    bool more = hdma->request == HDMA_REQUEST_GENERAL && !last;

    hdma->length = (hdma->length - 1) & HDMA5_LENGTH_BITS;

    if (last) {
        hdma->hblank_transfer = false;
    }

    if (!more) {
        hdma->request = HDMA_REQUEST_NONE;
        hdma->in_hblank = hdma->hblank_transfer &&
                          ppu_hblank_for_dma(hdma->ppu);
    }

    return more;
}

/*
 * gambatte's hdma_late_m3speedchange_* and hdma_transition_speedchange_* ROMs
 * show all of it: hdma5 the length and bit 7, hdmadst00 and hdmadst10 the block
 * and that there is no second one, ly and tima the time. That the bytes move
 * before the pause and not after it is assumed; VRAM is open then.
 */
bool hdma_meet_speed_switch(Hdma *hdma, bool to_double)
{
    if (hdma->request != HDMA_REQUEST_BLOCK) {
        return false;
    }

    if (to_double) {
        hdma_copy(hdma, HDMA_BLOCK_SIZE);
        hdma->hblank_transfer = false;
        hdma->request = HDMA_REQUEST_NONE;
    }

    return true;
}

void hdma_sync_state(Hdma *hdma, StateIo *io)
{
    bool available = hardware_in_cgb_mode(*hdma->hardware);

    state_u16(io, &hdma->source);
    state_require(io, hdma->source % HDMA_BLOCK_SIZE == 0);
    state_require(io, available || hdma->source == 0);
    state_u16(io, &hdma->destination);
    state_require(io, hdma->destination % HDMA_BLOCK_SIZE == 0);
    state_require(io, available || hdma->destination == 0);
    state_u8(io, &hdma->length);
    state_require(io, hdma->length <= HDMA5_LENGTH_BITS);
    state_require(io, available || hdma->length == HDMA5_LENGTH_BITS);
    state_bool(io, &hdma->hblank_transfer);
    state_require(io, available || !hdma->hblank_transfer);

    uint8_t request = (uint8_t)hdma->request;

    state_u8(io, &request);
    state_require(io, request <= HDMA_REQUEST_GENERAL);
    state_require(io, available || request == HDMA_REQUEST_NONE);

    /* Starting one is not possible while the other is under way. */
    state_require(io, request != HDMA_REQUEST_GENERAL ||
                      !hdma->hblank_transfer);
    hdma->request = (HdmaRequest)request;

    /* Not compared with the PPU: after HALT it is as old as the HALT. */
    state_bool(io, &hdma->in_hblank);
    state_require(io, available || !hdma->in_hblank);
}
