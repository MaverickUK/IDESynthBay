// The register table (docs/register-table.md): setup, and core 1's calls.
#include "ide_table.h"

#include <initializer_list>

#include <hardware/clocks.h>
#include <hardware/dma.h>
#include <hardware/gpio.h>
#include <hardware/irq.h>
#include <hardware/pio.h>
#include <hardware/sync.h>

#include "bus_observer.h"
#include "bus_sample.h"
#include "config.h"
#include "core1_ram.h"
#include "ide_table.pio.h"
#include "ide_table_write.pio.h"
#include "table_rules.h"

namespace ide_table {
bool sharing_on = false;
namespace {

// The address bits as the programs read them (DA2-0, CS0#, CS1#), for Y.
constexpr unsigned DATA_ADDRESS = 16;     // DA 0, CS0# low, CS1# high
constexpr unsigned COMMAND_ADDRESS = 23;  // DA 7, CS0# low
constexpr unsigned ADDRESS_PINS = 5;      // block 0's reads: DA0-2, CS0#, CS1#
// Each entry carries the address it answers in bits 8-15, as a pin read gives
// it (DA0-2, CS0#, CS1#): ide_table.pio's R0-R2 answer only that address.
constexpr uint32_t at(unsigned address) { return address << 8; }
constexpr unsigned ERROR_ADDRESS = 17, SECTOR_COUNT_ADDRESS = 18, LBA_LOW_ADDRESS = 19, LBA_MID_ADDRESS = 20,
                   LBA_HIGH_ADDRESS = 21, DEVICE_ADDRESS = 22, ALT_STATUS_ADDRESS = 14;  // DA 6, CS1# low
// BSY, DRDY, DSC: what a drive shows while busy (the Innostor bridge took a bare 80h as no
// wait needed, 12 Nov 2026).
constexpr uint32_t BUSY = DRIVE | 0xD0;
constexpr uint32_t DRIVEN_PINS = (0xFFFFu << cfg::PIN_DD0) | (1u << cfg::PIN_IORDY);
constexpr uint32_t PULL_NOBLOCK = 0x8080;  // pio_encode_pull(false, false), for core 1
constexpr uint32_t SET_PINS_0 = 0xe000, SET_PINS_1 = 0xe001;        // pio_encode_set(pio_pins, v)
constexpr uint32_t SET_PINDIRS_0 = 0xe080, SET_PINDIRS_1 = 0xe081;  // pio_encode_set(pio_pindirs, v)
constexpr uint32_t MOV_PINDIRS_NULL = 0xa063;  // mov pindirs, null
constexpr uint32_t SIDE_IORDY_RELEASE = 0xb042;  // nop side 0 (D: side-set 1 bit + enable)

PIO s_pio = nullptr;      // block 0: the read side
uint s_r0, s_r1, s_r2, s_d;
PIO s_wpio = nullptr;     // block 1: the write side
uint s_w, s_wd, s_c;
bool s_running = false;
uint32_t s_d_start = 0;  // `jmp` to D's start, for dReset
uint32_t s_d_midread = 0;  // and to where it waits out a read already under way
uint32_t s_reg_start = 0;  // `jmp` to R0-R2's start (sample), for restart

// DMA channels (the design note's table)
uint s_stream;            // a data-in block (and a spare word) into D's TX FIFO; chains Ka
uint s_c1;                // C's word: starts the busy writes
uint s_ka, s_kb;          // the busy word into R1's Status entry, then R2's Alternate Status
uint s_wdma;              // WD's words into the sector buffer
uint s_wring;             // W's samples into the ring

// The busy word, for Ka and Kb; a dummy for C1's word.
uint32_t s_busy_status = BUSY | at(COMMAND_ADDRESS), s_busy_alt = BUSY | at(ALT_STATUS_ADDRESS);  // Ka's and Kb's words
uint32_t s_dummy = 0;

// W's ring: 1,024 samples, aligned for the channel's address wrap. Nothing can
// tell a ring that was lapped (only its write address is known), so it holds
// four data-out blocks' writes: core 1 would have to be away for a millisecond.
// With 256, one block's worth, a whole lap read as no writes at all.
constexpr unsigned WRING_BITS = 12;  // bytes, as a power of two
constexpr uint32_t WRING_WORDS = (1u << WRING_BITS) / 4;
// At the top of RAM, beside bus_observer's ring (.ram_rings); not zeroed at
// start-up: only words the channel has written are read.
alignas(1u << WRING_BITS) __attribute__((section(".ram_rings.wring"))) uint32_t s_wring_buf[WRING_WORDS];
uint32_t s_wring_read = 0;
table_rules::HotStay s_hot;  // how long writeArrived may stay

// Sharing the cable with a real drive (share()). While it's selected the read
// side is stopped (s_quiet), so nothing of ours drives DD, IORDY or INTRQ; the
// entries go on being kept, ready for when ours is selected again.
table_rules::CableSelection s_selection;
volatile bool s_quiet = false;
bool s_stopped = false;               // console V: off the bus
volatile bool s_selected_again = false;  // for syncSelection
uint32_t s_sel_seen = 0;              // W's ring, as far as deviceWritten has looked
struct QuickOff {                     // what deviceWritten needs at once
    const volatile uint32_t* w_fstat;     // W's FIFO,
    uint32_t w_empty;                     // empty,
    const volatile uint32_t* write_addr;  // its channel's place in the ring,
    uint32_t other;                       // the real drive's DEV (CableSelection::selects),
    volatile uint32_t* ctrl_clear;        // the read side's state machines, stopped
    uint32_t read_side;
    uint32_t ours;                        // our DEV, as `other` (or none),
    volatile uint32_t* ctrl_set;          // and started,
    volatile uint32_t read_side_on;       // unless console V has it off the bus (0)
} s_quick_off;

// bus_observer's ring, read from here for Status reads (its own position).
const uint32_t* s_obs_ring = nullptr;
uint32_t s_obs_words = 0;
uint s_obs_dma = 0;
uint32_t s_obs_read = 0;

// What core 1 has armed, and whether the busy write it makes is accounted for.
bool s_c1_armed = false;
bool s_in_active = false, s_out_active = false;
uint32_t s_in_spare = 1;  // the spare words after the block under way (table_rules::spareWords)
volatile bool s_shown_busy = true;  // Status as last published, or a command just taken: writes are ignored
volatile uint32_t s_blocks_in = 0, s_blocks_out = 0;

// Core 1's interrupt at each write, off while a data-out block comes in: 256 of
// them, as little as 120 ns apart, and none is a register's.
__attribute__((always_inline)) inline void writeInterrupt(bool on) {
    const uint32_t source = 1u << (PIO_IRQ0_INTE_SM0_RXNEMPTY_LSB + s_w);
    if (on)
        hw_set_bits(&s_wpio->irq_ctrl[0].inte, source);
    else
        hw_clear_bits(&s_wpio->irq_ctrl[0].inte, source);
    if (!sharing_on) return;  // deviceWritten's, on the block's other line
    if (on)
        hw_set_bits(&s_wpio->irq_ctrl[1].inte, source);
    else
        hw_clear_bits(&s_wpio->irq_ctrl[1].inte, source);
}

// deviceWritten runs over everything else on core 1; writeArrived and the rest
// have the default priority, which publish() holds off (BASEPRI), not this one.
constexpr uint8_t SELECTION_PRIORITY = 0x00, WRITE_PRIORITY = PICO_DEFAULT_IRQ_PRIORITY;
__attribute__((always_inline)) inline uint32_t holdOffWrites() {
    uint32_t was;
    __asm volatile("mrs %0, basepri\n msr basepri, %1\n isb" : "=&r"(was) : "r"(uint32_t(WRITE_PRIORITY)) : "memory");
    return was;
}
__attribute__((always_inline)) inline void letWrites(uint32_t was) {
    __asm volatile("msr basepri, %0" : : "r"(was) : "memory");
}

uint claimDma() { return uint(dma_claim_unused_channel(true)); }

// A channel moving one word per trigger, reloaded each time it's triggered.
void oneShot(uint ch, enum dma_channel_transfer_size size, bool read_inc, uint dreq, uint chain_to,
             volatile void* write, const volatile void* read) {
    dma_channel_config c = dma_channel_get_default_config(ch);
    channel_config_set_transfer_data_size(&c, size);
    channel_config_set_read_increment(&c, read_inc);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, dreq);
    channel_config_set_chain_to(&c, chain_to);  // itself: no chain
    dma_channel_configure(ch, &c, write, read, 1, false);
}


void writeArrived();   // core 1's interrupts, below
void deviceWritten();

}  // namespace

void begin(bool iordy) {
    // The bus pins as ide_bus leaves them: inputs with no pulls (never pull-
    // downs: RP2350 erratum E9), INTRQ released for updateIntrq.
    for (unsigned pin = cfg::BUS_FIRST_PIN; pin <= cfg::BUS_LAST_PIN; ++pin) {
        if (pin == cfg::PIN_BOARD_LED) continue;
        gpio_init(pin);
        gpio_disable_pulls(pin);
    }
    gpio_put(cfg::PIN_INTRQ, 1);
    gpio_set_dir(cfg::PIN_INTRQ, false);

    // ---- Block 0: R0-R2 (ide_table_reg) and D (ide_table_data) ----
    uint reg_offset;
    bool ok = pio_claim_free_sm_and_add_program_for_gpio_range(&ide_table_reg_program, &s_pio, &s_r0, &reg_offset,
                                                               cfg::BUS_FIRST_PIN,
                                                               cfg::BUS_LAST_PIN - cfg::BUS_FIRST_PIN + 1, true);
    hard_assert(ok);
    hard_assert(pio_get_gpio_base(s_pio) == 0);  // `wait gpio 26` is DIOR#
    hard_assert(pio_can_add_program(s_pio, &ide_table_data_program));
    uint data_offset = pio_add_program(s_pio, &ide_table_data_program);
    s_r1 = uint(pio_claim_unused_sm(s_pio, true));
    s_r2 = uint(pio_claim_unused_sm(s_pio, true));
    s_d = uint(pio_claim_unused_sm(s_pio, true));

    for (unsigned i = 0; i < 16; ++i) pio_gpio_init(s_pio, cfg::PIN_DD0 + i);
    // IORDY is D's only for hosts that may look at it during a strobe. An Amiga
    // 1200's Gayle checks it before each one and starts no access while it's low,
    // and D pulls it low for 80 ns at every read that isn't the data register's
    // (the A1200's clock chip's strobes too), after which a weak pull-up takes
    // microseconds to raise it. With `iordy = off` the pin stays SIO's input
    // (gpio_init above), so D's side-set reaches no pin (docs/amiga.md).
    // Its pull-up is for boards without R53 (PCB rev 0.3): a buffered adapter
    // passes a floating line to Gayle as low. Pull-ups are safe (E9 is pull-downs).
    if (iordy)
        pio_gpio_init(s_pio, cfg::PIN_IORDY);
    else
        gpio_pull_up(cfg::PIN_IORDY);
    pio_sm_set_pins_with_mask(s_pio, s_d, 0, 1u << cfg::PIN_IORDY);  // IORDY's value 0: an output pulls it low
    pio_sm_set_pindirs_with_mask(s_pio, s_d, 0, DRIVEN_PINS);       // everything released
    // DIOR# skips the input synchroniser, so D pulls IORDY low inside tA (35 ns)
    // and R0-R2 drive DD within about 30 ns; everything else goes through it, and
    // R0-R2 and D first look at the address as of two cycles after the strobe,
    // then follow it while DIOR# is low (ide_table.pio).
    s_pio->input_sync_bypass &= ~(0xFFFFFFFFu >> (32 - (cfg::BUS_LAST_PIN + 1)));
    s_pio->input_sync_bypass |= 1u << (cfg::PIN_DIOR_N - pio_get_gpio_base(s_pio));

    const uint regs[3] = {s_r0, s_r1, s_r2};
    for (unsigned k = 0; k < 3; ++k) {
        pio_sm_config c = ide_table_reg_program_get_default_config(reg_offset);  // .fifo txget
        sm_config_set_in_pins(&c, cfg::PIN_DA0);  // a pin read is the address alone:
        sm_config_set_in_pin_count(&c, ADDRESS_PINS);  // DA0-2, CS0#, CS1#
        sm_config_set_jmp_pin(&c, cfg::PIN_DIOR_N);  // `jmp pin`: spin until the strobe
        sm_config_set_out_pins(&c, cfg::PIN_DD0, 16);
        sm_config_set_out_shift(&c, true, false, 32);
        pio_sm_init(s_pio, regs[k], reg_offset + ide_table_reg_offset_sample, &c);
        s_reg_start = pio_encode_jmp(reg_offset + ide_table_reg_offset_sample);
    }
    // The register image before anything reads it: nothing driven, BSY. After
    // pio_sm_init, which turns the FIFO into registers: written before, the
    // entries kept whatever they held, and R0's entry 0 answered every data
    // read over D (12 Nov 2026).
    for (uint sm : {s_r0, s_r1, s_r2})
        for (unsigned i = 0; i < 4; ++i) s_pio->rxf_putget[sm][i] = 0;
    s_pio->rxf_putget[s_r1][3] = s_busy_status;
    s_pio->rxf_putget[s_r2][2] = s_busy_alt;
    {
        pio_sm_config c = ide_table_data_program_get_default_config(data_offset);
        sm_config_set_in_pins(&c, cfg::PIN_DA0);  // as R0-R2: the address
        sm_config_set_in_pin_count(&c, ADDRESS_PINS);
        sm_config_set_jmp_pin(&c, cfg::PIN_DIOR_N);  // `jmp pin`: DIOR# has risen
        sm_config_set_out_pins(&c, cfg::PIN_DD0, 16);
        sm_config_set_sideset_pins(&c, cfg::PIN_IORDY);
        sm_config_set_out_shift(&c, true, false, 32);  // `out pins, 16` takes the low half
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_TX);  // 8 deep, as the data lane's ide_data_in
        pio_sm_init(s_pio, s_d, data_offset + ide_table_data_offset_top, &c);
        pio_sm_exec(s_pio, s_d, pio_encode_set(pio_y, DATA_ADDRESS));
        s_d_start = pio_encode_jmp(data_offset + ide_table_data_offset_top);
        s_d_midread = pio_encode_jmp(data_offset + ide_table_data_offset_isreg);
    }

    // ---- Block 1: W, WD and C (ide_table_write.pio); bus_observer joins them ----
    uint w_offset;
    ok = pio_claim_free_sm_and_add_program_for_gpio_range(&ide_table_write_program, &s_wpio, &s_w, &w_offset,
                                                          cfg::BUS_FIRST_PIN,
                                                          cfg::BUS_LAST_PIN - cfg::BUS_FIRST_PIN + 1, true);
    hard_assert(ok && s_wpio != s_pio && pio_get_gpio_base(s_wpio) == 0);
    hard_assert(pio_can_add_program(s_wpio, &ide_table_data_out_program));
    uint wd_offset = pio_add_program(s_wpio, &ide_table_data_out_program);
    hard_assert(pio_can_add_program(s_wpio, &ide_table_command_program));
    uint c_offset = pio_add_program(s_wpio, &ide_table_command_program);
    s_wd = uint(pio_claim_unused_sm(s_wpio, true));
    s_c = uint(pio_claim_unused_sm(s_wpio, true));
    s_wpio->input_sync_bypass &= ~(0xFFFFFFFFu >> (32 - (cfg::BUS_LAST_PIN + 1)));
    {
        pio_sm_config c = ide_table_write_program_get_default_config(w_offset);
        sm_config_set_in_pins(&c, cfg::PIN_DD0);
        sm_config_set_in_shift(&c, true, true, 32);  // autopush: one sample per write
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
        pio_sm_init(s_wpio, s_w, w_offset, &c);
    }
    {
        pio_sm_config c = ide_table_data_out_program_get_default_config(wd_offset);
        sm_config_set_in_pins(&c, cfg::PIN_DD0);
        sm_config_set_out_shift(&c, true, false, 32);
        sm_config_set_in_shift(&c, false, true, 16);  // shift left, autopush at 16: the word in the low half
        sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
        pio_sm_init(s_wpio, s_wd, wd_offset + ide_table_data_out_offset_top, &c);
        pio_sm_exec(s_wpio, s_wd, pio_encode_set(pio_y, DATA_ADDRESS));
    }
    {
        pio_sm_config c = ide_table_command_program_get_default_config(c_offset);
        sm_config_set_in_pins(&c, cfg::PIN_DD0);
        sm_config_set_sideset_pins(&c, cfg::PIN_INTRQ);  // low as a Command write starts
        sm_config_set_set_pins(&c, cfg::PIN_INTRQ, 1);   // setIntrq's forced SETs
        sm_config_set_out_shift(&c, true, false, 32);
        pio_sm_init(s_wpio, s_c, c_offset + ide_table_command_offset_top, &c);
        pio_sm_exec(s_wpio, s_c, pio_encode_set(pio_y, COMMAND_ADDRESS));
        pio_gpio_init(s_wpio, cfg::PIN_INTRQ);  // C owns INTRQ now
        pio_sm_exec(s_wpio, s_c, pio_encode_set(pio_pins, 0));     // low,
        pio_sm_exec(s_wpio, s_c, pio_encode_set(pio_pindirs, 0));  // and released
    }

    // ---- DMA ----
    s_stream = claimDma();
    s_c1 = claimDma();
    s_ka = claimDma();
    s_kb = claimDma();
    s_wdma = claimDma();
    s_wring = claimDma();
    {  // The data-in stream: 16-bit words into D's TX FIFO (both halves), paced by its
       // DREQ, as the data lane's; each block sets the source and count, and its
       // completion starts the busy write.
        dma_channel_config c = dma_channel_get_default_config(s_stream);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
        channel_config_set_read_increment(&c, true);
        channel_config_set_write_increment(&c, false);
        channel_config_set_dreq(&c, pio_get_dreq(s_pio, s_d, true));
        channel_config_set_chain_to(&c, s_ka);
        dma_channel_configure(s_stream, &c, &s_pio->txf[s_d], nullptr, 0, false);
    }
    // The busy writes: Ka into R1's Status entry, Kb into R2's Alternate Status.
    oneShot(s_ka, DMA_SIZE_32, false, DREQ_FORCE, s_kb, &s_pio->rxf_putget[s_r1][3], &s_busy_status);
    oneShot(s_kb, DMA_SIZE_32, false, DREQ_FORCE, s_kb, &s_pio->rxf_putget[s_r2][2], &s_busy_alt);
    // C1: C's word at a Command write.
    oneShot(s_c1, DMA_SIZE_32, false, pio_get_dreq(s_wpio, s_c, false), s_ka, &s_dummy, &s_wpio->rxf[s_c]);
    {  // WD: a block's words into the sector buffer, then the busy writes
        dma_channel_config c = dma_channel_get_default_config(s_wdma);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_16);
        channel_config_set_read_increment(&c, false);
        channel_config_set_write_increment(&c, true);
        channel_config_set_dreq(&c, pio_get_dreq(s_wpio, s_wd, false));
        channel_config_set_chain_to(&c, s_ka);
        dma_channel_configure(s_wdma, &c, nullptr, &s_wpio->rxf[s_wd], 0, false);
    }
    {  // W: every write sample into the ring, for ever
        dma_channel_config c = dma_channel_get_default_config(s_wring);
        channel_config_set_transfer_data_size(&c, DMA_SIZE_32);
        channel_config_set_read_increment(&c, false);
        channel_config_set_write_increment(&c, true);
        channel_config_set_ring(&c, true, WRING_BITS);
        channel_config_set_dreq(&c, pio_get_dreq(s_wpio, s_w, false));
        dma_channel_configure(s_wring, &c, s_wring_buf, &s_wpio->rxf[s_w], dma_encode_endless_transfer_count(),
                              true);
    }
    s_wring_read = 0;

    // Core 1's interrupt at each write (this runs on core 1), for the registers
    // that read back as written. W's FIFO is non-empty only until its channel
    // has taken the word, but the pending interrupt stays.
    const uint32_t cycles_per_us = clock_get_hz(clk_sys) / 1000000;
    s_hot.setup(cfg::TABLE_HOT_US * cycles_per_us, cfg::TABLE_HOT_MAX_US * cycles_per_us);
    irq_set_exclusive_handler(uint(PIO_IRQ_NUM(s_wpio, 0)), writeArrived);
    irq_set_priority(uint(PIO_IRQ_NUM(s_wpio, 0)), WRITE_PRIORITY);  // what publish() holds off
    if (sharing_on) {
        s_quick_off = {&s_wpio->fstat, 1u << (PIO_FSTAT_RXEMPTY_LSB + s_w), &dma_hw->ch[s_wring].write_addr,
                       s_selection.others(), &hw_clear_alias(s_pio)->ctrl,
                       (1u << s_r0) | (1u << s_r1) | (1u << s_r2) | (1u << s_d), s_selection.mine(),
                       &hw_set_alias(s_pio)->ctrl, (1u << s_r0) | (1u << s_r1) | (1u << s_r2) | (1u << s_d)};
        irq_set_exclusive_handler(uint(PIO_IRQ_NUM(s_wpio, 1)), deviceWritten);
        irq_set_priority(uint(PIO_IRQ_NUM(s_wpio, 1)), SELECTION_PRIORITY);
    }
    writeInterrupt(true);
    irq_set_enabled(uint(PIO_IRQ_NUM(s_wpio, 0)), true);
    if (sharing_on) irq_set_enabled(uint(PIO_IRQ_NUM(s_wpio, 1)), true);

    // Go: the write side first, so no write is missed once reads are answered.
    pio_sm_set_enabled(s_wpio, s_w, true);
    pio_sm_set_enabled(s_wpio, s_wd, true);
    pio_sm_set_enabled(s_wpio, s_c, true);
    armCommandBusy();
    // Sharing: quiet from the start if the real drive is device 0, and if the
    // host has selected it since the write side started.
    const uint32_t irq = save_and_disable_interrupts();
    if (!s_quiet) pio_set_sm_mask_enabled(s_pio, (1u << s_r0) | (1u << s_r1) | (1u << s_r2) | (1u << s_d), true);
    restore_interrupts(irq);
    s_running = true;
}

void share(uint8_t ours) {
    sharing_on = true;
    s_selection.setup(ours);
    s_quiet = s_selection.external();
}

bool running() { return s_running; }

void attachObserver() {
    if (!bus_observer::running()) return;
    s_obs_words = bus_observer::ringWords();
    s_obs_dma = bus_observer::ringChannel();
    s_obs_read = (dma_hw->ch[s_obs_dma].write_addr - uint32_t(uintptr_t(bus_observer::ring()))) / 4;
    s_obs_ring = bus_observer::ring();
}

// ---- Core 1 ----------------------------------------------------------------------

namespace {

__attribute__((always_inline)) inline bool dmaBusy(uint ch) {
    return dma_hw->ch[ch].ctrl_trig & DMA_CH0_CTRL_TRIG_BUSY_BITS;
}

// dma_channel_abort(), inline: stops once in-flight transfers retire.
__attribute__((always_inline)) inline void dmaAbort(uint ch) {
    dma_hw->abort = 1u << ch;
    while (dma_hw->abort & (1u << ch)) {
    }
}

// Triggers a one-word channel again (its count reloads).
__attribute__((always_inline)) inline void dmaRetrigger(uint ch) { dma_hw->multi_channel_trigger = 1u << ch; }

// D back at its start with an empty FIFO: before each data-in block, as the
// data lane resets ide_data_in (written out: no SDK calls on core 1).
__attribute__((always_inline)) inline uint32_t readSide() {
    return (1u << s_r0) | (1u << s_r1) | (1u << s_r2) | (1u << s_d);
}
// Starts state machines of the read side, unless the real drive is selected
// (sharing): deviceWritten can come between a look at s_quiet and the start.
__attribute__((always_inline)) inline void startReadSide(uint32_t mask) {
    const uint32_t irq = save_and_disable_interrupts();
    if (!s_quiet) hw_set_bits(&s_pio->ctrl, mask);
    restore_interrupts(irq);
}

__attribute__((always_inline)) inline void dReset() {
    hw_clear_bits(&s_pio->ctrl, 1u << s_d);
    // Empty the FIFO by pulling its words, as D itself would. (Toggling FJOIN_RX,
    // as pio_sm_clear_fifos does, leaves a TX-joined FIFO as it was: the old
    // block's last words came first in the next. Toggling FJOIN_TX empties it,
    // but behind the DMA's back: the stream's channel then put in eight words
    // and no more. 12 Nov 2026.)
    for (unsigned n = 0; n < 8 && ((s_pio->flevel >> (s_d * 8)) & 0xF); ++n) s_pio->sm[s_d].instr = PULL_NOBLOCK;
    hw_set_bits(&s_pio->ctrl, 1u << (PIO_CTRL_SM_RESTART_LSB + s_d));
    // To its start; or, with a read under way (the host polling Status for the
    // DRQ this block brings), to where it waits that read out. From its start it
    // took the read as new and pulled IORDY low a second time, mid-strobe, and
    // the Innostor bridge's IORDY takes a microsecond to rise again.
    s_pio->sm[s_d].instr = (sio_hw->gpio_in & (1u << cfg::PIN_DIOR_N)) ? s_d_start : s_d_midread;
    startReadSide(1u << s_d);
}

// Sharing: the read side off the bus, or back on it, with interrupts held off
// or from deviceWritten. Off is one store, wherever the state machines are;
// then DD and IORDY are let go, in case a read was under way, and INTRQ, and
// they're put at their starts, so that one store brings them back too.
__attribute__((always_inline)) inline void showSelection() {
    const bool quiet = s_selection.external();
    if (quiet == s_quiet) return;
    PIO pio = s_pio;
    const uint d = s_d;
    if (quiet) {
        hw_clear_bits(&pio->ctrl, readSide());
        pio->sm[d].instr = MOV_PINDIRS_NULL;
        s_wpio->sm[s_c].instr = SET_PINDIRS_0;
        pio->sm[d].instr = SIDE_IORDY_RELEASE;
        s_quiet = true;
        hw_set_bits(&pio->ctrl, readSide() << PIO_CTRL_SM_RESTART_LSB);
        pio->sm[s_r0].instr = s_reg_start;
        pio->sm[s_r1].instr = s_reg_start;
        pio->sm[s_r2].instr = s_reg_start;
        pio->sm[d].instr = s_d_start;
        return;
    }
    s_quiet = false;
    s_selected_again = true;
    if (!s_stopped) hw_set_bits(&pio->ctrl, readSide());  // else console V's restart() does it
}

// Sharing: core 1's first interrupt at each write, over everything else it does
// (publish() included), so the table is off the bus before the host's first read
// of the real drive. ATA has the host wait 400 ns for that after a Device write.
//
// The usual case first, with everything it needs worked out by begin(): the
// newest write selects the real drive, and one store takes the table off the
// bus; or ours, and one puts it back. The rest (every write since last time,
// and INTRQ) follows.
CORE1_RAM_TABLE __attribute__((noinline)) void deviceWrittenRest(uint32_t write_addr) {
    const uint32_t written = (write_addr - uint32_t(uintptr_t(s_wring_buf))) / 4;
    uint32_t i = s_sel_seen;
    for (; i != written; i = (i + 1) % WRING_WORDS) s_selection.wrote(s_wring_buf[i]);
    s_sel_seen = i;
    showSelection();
}
CORE1_RAM_TABLE void deviceWritten() {
    const QuickOff& q = s_quick_off;
    for (unsigned n = 0; n < 50 && !(*q.w_fstat & q.w_empty); ++n) {  // W's channel takes the word
    }
    const uint32_t write_addr = *q.write_addr;
    [[maybe_unused]] const uint32_t settle = *q.write_addr;  // as in writeArrived: a few cycles for the word to land
    constexpr uint32_t WRAP = WRING_WORDS * 4 - 1;           // the ring is aligned to its size
    const uint32_t newest = *reinterpret_cast<const volatile uint32_t*>((write_addr & ~WRAP) | ((write_addr - 4) & WRAP));
    if (table_rules::CableSelection::selects(newest, q.other)) *q.ctrl_clear = q.read_side;
    else if (table_rules::CableSelection::selects(newest, q.ours)) *q.ctrl_set = q.read_side_on;
    deviceWrittenRest(write_addr);
}

// Whether a busy write the DMA made isn't accounted for yet: C1 fired for a
// command core 1 hasn't taken, or a block's busy write fired before core 1
// finished the block. Then Status must stay BSY whatever the device says.
__attribute__((always_inline)) inline bool busyOwed() {
    return (s_c1_armed && !dmaBusy(s_c1)) || (s_in_active && !dmaBusy(s_stream)) || (s_out_active && !dmaBusy(s_wdma));
}

// The writes in W's ring that core 1 hasn't taken yet and that read back as
// written (table_rules::readsBack): `put(register, value)` for each, in order.
template <class Put>
__attribute__((always_inline)) inline void pendingWrites(Put put) {
    const uint32_t written = (dma_hw->ch[s_wring].write_addr - uint32_t(uintptr_t(s_wring_buf))) / 4;
    for (uint32_t i = s_wring_read; i != written; i = (i + 1) % WRING_WORDS) {
        const uint32_t sample = s_wring_buf[i];
        if (const unsigned reg = table_rules::readsBack(sample)) put(reg, sample & 0xFF);
    }
}

// A write has arrived: into the table at once, for a host that reads it straight
// back; the device gets it from the ring as before. Not while busy, when a drive
// ignores register writes. Core 1's only interrupt that touches the table.
//
// After a register write it stays, and puts the ones that follow in the table
// within about 100 ns, until a write that isn't a register's (a Command) or
// cfg::TABLE_HOT_US with none, and never past HotStay's limit. publish() holds the interrupt off for over a
// microsecond, and the write before is what makes core 1 publish: an Amiga
// 1200 writes Device, then LBA Mid, and reads LBA Mid back at once, and found
// the old value in most of its starts (28 Dec 2026, docs/amiga.md).
uint32_t s_seen = 0;  // the ring's position as this interrupt last left it
CORE1_RAM_TABLE void writeArrived() {
    const volatile uint32_t& write_addr = dma_hw->ch[s_wring].write_addr;
    const uint32_t ring = uint32_t(uintptr_t(s_wring_buf));
    uint32_t seen = (write_addr - ring) / 4;
    const uint32_t from = s_seen;
    s_seen = seen;
    if (s_shown_busy || busyOwed()) return;
    PIO pio = s_pio;
    const uint r0 = s_r0, r1 = s_r1;
    auto put = [pio, r0, r1](unsigned reg, uint32_t value) __attribute__((always_inline)) {
        pio->rxf_putget[reg < 4 ? r0 : r1][reg & 3] = DRIVE | value | at(DATA_ADDRESS + reg);
    };
    // Only the writes since last time: publish() puts in the older ones the loop
    // hasn't taken. Going over all of those here took longer with each one, and
    // left the loop almost no time while a host kept writing (dev.22).
    for (uint32_t i = from; i != seen; i = (i + 1) % WRING_WORDS) {
        const uint32_t sample = s_wring_buf[i];
        if (const unsigned reg = table_rules::readsBack(sample)) put(reg, sample & 0xFF);
    }
    if (from == seen || !table_rules::readsBack(s_wring_buf[(seen + WRING_WORDS - 1) % WRING_WORDS])) return;
    s_hot.begin(m33_hw->dwt_cyccnt);
    bool registers = true;  // until a Command
    while (registers && s_hot.staying(m33_hw->dwt_cyccnt)) {
        const uint32_t written = (write_addr - ring) / 4;
        if (written == seen) continue;
        [[maybe_unused]] const uint32_t settle = write_addr;  // the address moves as the word is sent: a few cycles for it to land
        while (seen != written) {
            const uint32_t sample = s_wring_buf[seen];
            seen = (seen + 1) % WRING_WORDS;
            s_seen = seen;
            const unsigned reg = table_rules::readsBack(sample);
            if (!reg) {  // a Command: core 1's loop must have it. Any after it interrupt again
                registers = false;
                break;
            }
            put(reg, sample & 0xFF);
        }
        s_hot.wrote(m33_hw->dwt_cyccnt);
    }
    s_hot.end(m33_hw->dwt_cyccnt);
}

}  // namespace

CORE1_RAM_TABLE void publish(const Image& device) {
    PIO pio = s_pio;
    // The device doesn't have the writes still in the ring: they go over its
    // registers here, or this would undo writeArrived's work until the next
    // publish. One that arrives from here on interrupts once we're done.
    const uint32_t was = holdOffWrites();  // not deviceWritten: it never touches the entries
    Image image = device;
    if (!(device.status & 0x80) && !busyOwed()) {
        uint32_t* const regs[7] = {nullptr, nullptr, &image.sector_count, &image.lba_low, &image.lba_mid, &image.lba_high,
                                   &image.device};
        pendingWrites([&regs](unsigned reg, uint32_t value) { *regs[reg] = DRIVE | value; });
    }
    pio->rxf_putget[s_r0][1] = image.error | at(ERROR_ADDRESS);
    pio->rxf_putget[s_r0][2] = image.sector_count | at(SECTOR_COUNT_ADDRESS);
    pio->rxf_putget[s_r0][3] = image.lba_low | at(LBA_LOW_ADDRESS);
    pio->rxf_putget[s_r1][0] = image.lba_mid | at(LBA_MID_ADDRESS);
    pio->rxf_putget[s_r1][1] = image.lba_high | at(LBA_HIGH_ADDRESS);
    pio->rxf_putget[s_r1][2] = image.device | at(DEVICE_ADDRESS);
    // Status last, and checked again after: a busy write that lands between the
    // check and the write would otherwise be overwritten.
    uint32_t status = busyOwed() ? BUSY : image.status;
    pio->rxf_putget[s_r1][3] = status | at(COMMAND_ADDRESS);
    pio->rxf_putget[s_r2][2] = status | at(ALT_STATUS_ADDRESS);
    if (status != BUSY && busyOwed()) {
        pio->rxf_putget[s_r1][3] = s_busy_status;
        pio->rxf_putget[s_r2][2] = s_busy_alt;
        status = BUSY;
    }
    s_shown_busy = status & 0x80;
    letWrites(was);
}

CORE1_RAM_TABLE bool syncSelection(bool external) {
    // Nearly always nothing to do: found without holding deviceWritten off
    if (external == s_quiet && !s_selected_again) return false;
    const uint32_t irq = save_and_disable_interrupts();
    // Only when the device has had every write: before that deviceWritten knows more.
    const uint32_t written = (dma_hw->ch[s_wring].write_addr - uint32_t(uintptr_t(s_wring_buf))) / 4;
    if (written == s_wring_read) {
        s_sel_seen = written;  // it doesn't look at a data-out block's words (writeInterrupt)
        s_selection.set(external);
        showSelection();
    }
    const bool again = s_selected_again;
    s_selected_again = false;
    restore_interrupts(irq);
    return again;
}

CORE1_RAM_TABLE bool popWrite(uint32_t& sample) {
    uint32_t written = (dma_hw->ch[s_wring].write_addr - uint32_t(uintptr_t(s_wring_buf))) / 4;
    if (written == s_wring_read) {
        s_hot.caughtUp();
        return false;
    }
    sample = s_wring_buf[s_wring_read];
    s_wring_read = (s_wring_read + 1) % WRING_WORDS;
    return true;
}

// The observer's ring, read in order: s_obs_count counts every entry taken, so
// a position is absolute (it doesn't wrap as the ring's index does).
uint32_t s_obs_count = 0;
volatile uint32_t s_busy_reads = 0;
CORE1_RAM_TABLE uint32_t busyStatusReads() { return s_busy_reads; }

CORE1_RAM_TABLE uint32_t observerPosition() {
    if (!s_obs_ring) return 0;
    uint32_t written = (dma_hw->ch[s_obs_dma].write_addr - uint32_t(uintptr_t(s_obs_ring))) / 4;
    return s_obs_count + (written - s_obs_read + s_obs_words) % s_obs_words;
}

// A Status read at or after absolute position `since` (when the interrupt it
// would acknowledge was raised), showing the device not busy: earlier ones,
// and ones answered before the raise, belong to an earlier interrupt.
CORE1_RAM_TABLE bool statusReadSince(uint32_t since) {
    if (!s_obs_ring) return false;
    uint32_t written = (dma_hw->ch[s_obs_dma].write_addr - uint32_t(uintptr_t(s_obs_ring))) / 4;
    bool seen = false;
    while (s_obs_read != written) {
        uint32_t word = s_obs_ring[s_obs_read];
        s_obs_read = (s_obs_read + 1) % s_obs_words;
        // A Status read the host saw BSY in came before the interrupt (the device
        // raises it only once it isn't busy), even if its strobe ended after the
        // raise: the slice 4 writes lost their interrupt to one (12 Nov 2026).
        if (((word >> 16) & 0x1F) == COMMAND_ADDRESS) {
            if (word & 0x80)
                s_busy_reads = s_busy_reads + 1;
            else if (int32_t(s_obs_count - since) >= 0)
                seen = true;
        }
        s_obs_count = s_obs_count + 1;
    }
    return seen;
}

// Console V: the drive off the bus, as if unplugged. R0-R2 and D stopped and
// DD, IORDY and INTRQ released; restart() brings them back at their starts.
CORE1_RAM_TABLE void stop() {
    s_stopped = true;
    s_quick_off.read_side_on = 0;
    hw_clear_bits(&s_pio->ctrl, (1u << s_r0) | (1u << s_r1) | (1u << s_r2) | (1u << s_d));
    s_pio->sm[s_d].instr = MOV_PINDIRS_NULL;   // DD released (D's OUT mapping is DD0-15)
    s_pio->sm[s_d].instr = SIDE_IORDY_RELEASE;  // IORDY released (D's side-set)
    setIntrq(false, false);
}

CORE1_RAM_TABLE void restart() {
    uint32_t mask = (1u << s_r0) | (1u << s_r1) | (1u << s_r2) | (1u << s_d);
    for (uint sm : {s_r0, s_r1, s_r2}) {
        hw_set_bits(&s_pio->ctrl, 1u << (PIO_CTRL_SM_RESTART_LSB + sm));
        s_pio->sm[sm].instr = s_reg_start;
    }
    dReset();  // D at its start, its FIFO empty (and enabled)
    // The writes the host made meanwhile (an adapter probing for a drive) are
    // dropped, as ide_bus clears its FIFOs: replayed, they ran old commands.
    s_wring_read = (dma_hw->ch[s_wring].write_addr - uint32_t(uintptr_t(s_wring_buf))) / 4;
    while ((s_wpio->flevel >> (s_wd * 8 + 4)) & 0xF) (void)s_wpio->rxf[s_wd];
    while ((s_wpio->flevel >> (s_c * 8 + 4)) & 0xF) (void)s_wpio->rxf[s_c];
    s_stopped = false;
    s_quick_off.read_side_on = mask;
    // C's busy write fired for a dropped command: armed again, or Status would
    // stay BSY for a command nobody will take (busyOwed).
    if (!dmaBusy(s_c1)) armCommandBusy();
    startReadSide(mask);
}

// RESET# released: nothing written before it counts. A host powering up can put
// glitches on DIOW# with the address moving (an Amiga 1200, 28 Dec 2026). C
// decides at the strobe's start and W samples at its end, so C can take one for
// a Command write that never reaches W's ring: its busy write has fired, no
// command comes to account for it, and Status stays BSY (busyOwed) with the
// host's register writes ignored, until the host sends a command regardless.
CORE1_RAM_TABLE void afterReset() {
    s_wring_read = (dma_hw->ch[s_wring].write_addr - uint32_t(uintptr_t(s_wring_buf))) / 4;
    while ((s_wpio->flevel >> (s_c * 8 + 4)) & 0xF) (void)s_wpio->rxf[s_c];
    if (!dmaBusy(s_c1)) armCommandBusy();
}

CORE1_RAM_TABLE void armCommandBusy() {
    s_shown_busy = true;  // the command just taken: busy until the next publish
    dmaRetrigger(s_c1);  // waits for C's next word
    s_c1_armed = true;
}

// INTRQ: C lowers it itself as a Command write starts; core 1 sets it here when
// the device's interrupt changes (forced instructions on C, which waits
// meanwhile, with SET pins = INTRQ).
volatile uint32_t s_intrq_rises = 0;  // times core 1 drove INTRQ high, for `s`
uint32_t intrqRises() { return s_intrq_rises; }
CORE1_RAM_TABLE void setIntrq(bool asserted, bool driven) {
    if (asserted && driven) s_intrq_rises = s_intrq_rises + 1;
    s_wpio->sm[s_c].instr = asserted ? SET_PINS_1 : SET_PINS_0;
    const uint32_t irq = save_and_disable_interrupts();  // sharing: never over deviceWritten's release
    s_wpio->sm[s_c].instr = driven && !s_quiet ? SET_PINDIRS_1 : SET_PINDIRS_0;
    restore_interrupts(irq);
}

CORE1_RAM_TABLE void startDataIn(const uint16_t* words, uint16_t count) {
    if (dmaBusy(s_stream)) dmaAbort(s_stream);  // only if running: an idle channel aborted lost its pacing
    dReset();
    s_in_spare = table_rules::spareWords(count);
    dma_hw->ch[s_stream].read_addr = uint32_t(uintptr_t(words));
    dma_hw->ch[s_stream].al1_transfer_count_trig = uint32_t(count) + s_in_spare;  // and the spare words; go
    // The first words in D's FIFO before the caller publishes DRQ, so the host
    // can't read word 0 before it's there (D's pull doesn't wait).
    const uint32_t want = table_rules::FIFO_WORDS;  // a block and its spares are always more
    for (uint32_t spins = 0; ((s_pio->flevel >> (s_d * 8)) & 0xF) < want && spins < 2000; ++spins) {
    }
    s_in_active = true;
}

CORE1_RAM_TABLE bool dataInActive() { return s_in_active; }

// The host has read the whole block: every word in the FIFO, and only the
// spares left in it (D never pulls those).
CORE1_RAM_TABLE bool dataInDone() {
    return s_in_active && !dmaBusy(s_stream) && ((s_pio->flevel >> (s_d * 8)) & 0xF) <= s_in_spare;
}

CORE1_RAM_TABLE void stopDataIn() {
    if (s_in_active && !dmaBusy(s_stream)) s_blocks_in = s_blocks_in + 1;
    // A block cut short (a new command, SRST, a reset) leaves words behind: the
    // stream's, and up to 8 in D's FIFO, which a host reading data before the
    // next block's DRQ would get as if they were its answer. Empty it, so such a
    // read gets junk, as outside any block. A block read to its end leaves only
    // the spares, which startDataIn's reset takes: not here, where the host may
    // still be in the last word's strobe.
    const bool running = dmaBusy(s_stream);
    if (running) dmaAbort(s_stream);  // never an idle channel (see startDataIn)
    if (running || ((s_pio->flevel >> (s_d * 8)) & 0xF) > s_in_spare) dReset();
    s_in_active = false;
}

CORE1_RAM_TABLE void startDataOut(uint16_t* dest, uint16_t count) {
    writeInterrupt(false);
    if (dmaBusy(s_wdma)) dmaAbort(s_wdma);
    // Words WD took outside a block (a block cut short by a reset, with the host
    // still writing) would come first in this one: empty its FIFO. The host
    // can't have written any of this block yet: it hasn't seen DRQ.
    while ((s_wpio->flevel >> (s_wd * 8 + 4)) & 0xF) (void)s_wpio->rxf[s_wd];
    dma_hw->ch[s_wdma].write_addr = uint32_t(uintptr_t(dest));
    dma_hw->ch[s_wdma].al1_transfer_count_trig = count;  // and go
    s_out_active = true;
}

CORE1_RAM_TABLE bool dataOutActive() { return s_out_active; }
CORE1_RAM_TABLE bool dataOutDone() { return s_out_active && !dmaBusy(s_wdma); }

CORE1_RAM_TABLE void stopDataOut() {
    if (s_out_active && !dmaBusy(s_wdma)) s_blocks_out = s_blocks_out + 1;
    if (dmaBusy(s_wdma)) dmaAbort(s_wdma);
    s_out_active = false;
    writeInterrupt(true);
}

CORE1_RAM_TABLE uint32_t blocksIn() { return s_blocks_in; }
CORE1_RAM_TABLE uint32_t blocksOut() { return s_blocks_out; }

// ---- Core 0: console `R` ------------------------------------------------------------

// The newest `count` words of a ring, oldest first, each as the access it was:
// register (0-7 the command block, c0-c7 the control block, -- no chip select)
// and DD; runs of the same one as xN. Bits 0-20 are the same in both rings.
static void printRing(Print& out, const char* name, const uint32_t* ring, uint32_t words, uint32_t written, uint32_t count) {
    out.printf("TABLE %s", name);
    uint32_t last = ~0u;
    unsigned run = 0, on_line = 0;
    auto flush = [&]() {
        if (!run) return;
        const uint32_t address = (last >> 16) & 0x1F;  // DA2-0, CS0#, CS1#
        const unsigned cs = address >> 3, da = address & 7;
        out.printf(cs == 2 ? " %u=%04lx" : cs == 1 ? " c%u=%04lx" : " -%u=%04lx", da, (unsigned long)(last & 0xFFFF));
        if (run > 1) out.printf("x%u", run);
        if (++on_line % 16 == 0) out.printf("\nTABLE %s", name);
    };
    for (uint32_t k = count; k > 0; --k) {
        const uint32_t word = ring[(written + words - k) % words] & 0x1FFFFF;
        if (word == last) {
            ++run;
            continue;
        }
        flush();
        last = word;
        run = 1;
    }
    flush();
    out.println();
}

// For a host that sends no commands: the last register writes and reads on the
// bus, and C's busy write (the entries can't be read back in this FIFO mode). In flash; only reads, and only
// what the hardware and core 1 keep anyway. The rings hold junk from before
// they first filled.
void printState(Print& out) {
    if (!s_running) {
        out.println("TABLE not running");
        return;
    }
    const uint32_t written = (dma_hw->ch[s_wring].write_addr - uint32_t(uintptr_t(s_wring_buf))) / 4;
    out.printf("TABLE c1_armed=%d c1_fired=%d c_waiting=%lu shown_busy=%d in=%d out=%d writes_waiting=%lu reads_behind=%lu\n", s_c1_armed,
               !dmaBusy(s_c1), (unsigned long)((s_wpio->flevel >> (s_c * 8 + 4)) & 0xF), s_shown_busy, s_in_active, s_out_active,
               (unsigned long)((written - s_wring_read) % WRING_WORDS), (unsigned long)(observerPosition() - s_obs_count));
    printRing(out, "writes", s_wring_buf, WRING_WORDS, written, 64);
    if (s_obs_ring)
        printRing(out, "reads", s_obs_ring, s_obs_words,
                  (dma_hw->ch[s_obs_dma].write_addr - uint32_t(uintptr_t(s_obs_ring))) / 4, 128);
}

}  // namespace ide_table
