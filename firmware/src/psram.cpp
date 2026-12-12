// PCB rev 0.4's PSRAM (psram.h). Core 0 only.
//
// detectChip() and setUpChip() are adapted from Arduino-Pico's psram.cpp,
// itself from SparkFun's sparkfun-pico (MIT licence, Copyright (c) 2024
// SparkFun Electronics). Arduino-Pico runs them at start-up when built with
// RP2350_PSRAM_CS; we don't build with it, because that would claim GPIO 47
// on every board before the firmware can tell which board it's on.
#include "psram.h"

#include <Arduino.h>
#include <hardware/clocks.h>
#include <hardware/gpio.h>
#include <hardware/regs/addressmap.h>
#include <hardware/structs/qmi.h>
#include <hardware/structs/xip_ctrl.h>
#include <hardware/sync.h>

#include <cstdio>

// In the SDK's libpico, but its header (hardware/xip_cache.h) isn't on
// Arduino-Pico's include path.
extern "C" void xip_cache_invalidate_range(uintptr_t start_offset, uintptr_t size_bytes);

#include "board.h"
#include "config.h"
#include "psram_test.h"

namespace psram {

// The QSPI's second chip select maps its device at 16 MB into the XIP
// window: cached at 0x11000000, and uncached (no cache allocation either) at
// 0x15000000. The test uses the uncached window, so it checks the chip, not
// the cache, and doesn't evict the flash code core 0 runs from the cache.
static volatile uint32_t* const UNCACHED = reinterpret_cast<volatile uint32_t*>(XIP_NOCACHE_NOALLOC_BASE + 0x01000000);
static volatile uint32_t* const CACHED = reinterpret_cast<volatile uint32_t*>(XIP_BASE + 0x01000000);

// The APS6404L is rated 133 MHz; Arduino-Pico's default, kept.
constexpr uint32_t MAX_SCK_HZ = 109000000;
constexpr uint8_t KGD_PASS = 0x5D;  // "known good die": the chip answered

static size_t s_size = 0;
static const char* s_reserved_by = nullptr;  // reserve(): data lives in it
static uint8_t s_kgd = 0, s_eid = 0;
static bool s_tried = false;

// Reads the chip's ID through the interface's direct mode. Interrupts off and
// core 1 paused: no code can run from flash until direct mode ends.
static void __no_inline_not_in_flash_func(detectChip)(uint8_t* kgd, uint8_t* eid) {
    qmi_hw->direct_csr = 30 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS;
    // The last XIP transfer's cooldown must end before the first direct one.
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {
    }
    // Leave QPI mode (0xF5, sent four bits wide), in case a warm restart left
    // the chip in it: its ID is read one bit wide.
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    qmi_hw->direct_tx = QMI_DIRECT_TX_OE_BITS | QMI_DIRECT_TX_IWIDTH_VALUE_Q << QMI_DIRECT_TX_IWIDTH_LSB | 0xf5;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {
    }
    (void)qmi_hw->direct_rx;
    qmi_hw->direct_csr &= ~QMI_DIRECT_CSR_ASSERT_CS1N_BITS;

    // Read ID (0x9F): three address bytes, then the manufacturer's ID, KGD, EID.
    qmi_hw->direct_csr |= QMI_DIRECT_CSR_ASSERT_CS1N_BITS;
    for (int i = 0; i < 7; ++i) {
        qmi_hw->direct_tx = i == 0 ? 0x9f : 0xff;
        while ((qmi_hw->direct_csr & QMI_DIRECT_CSR_TXEMPTY_BITS) == 0) {
        }
        while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {
        }
        uint8_t b = qmi_hw->direct_rx;
        if (i == 5) *kgd = b;
        if (i == 6) *eid = b;
    }
    qmi_hw->direct_csr &= ~(QMI_DIRECT_CSR_ASSERT_CS1N_BITS | QMI_DIRECT_CSR_EN_BITS);
}

// Puts the chip in QPI mode and gives the interface its timing and commands,
// as Arduino-Pico does for the APS6404. The divisor and delays are worked out
// by the caller (from flash code, before direct mode).
static void __no_inline_not_in_flash_func(setUpChip)(uint32_t timing) {
    qmi_hw->direct_csr = 10 << QMI_DIRECT_CSR_CLKDIV_LSB | QMI_DIRECT_CSR_EN_BITS | QMI_DIRECT_CSR_AUTO_CS1N_BITS;
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {
    }
    qmi_hw->direct_tx = QMI_DIRECT_TX_NOPUSH_BITS | 0x35;  // enter QPI mode
    while (qmi_hw->direct_csr & QMI_DIRECT_CSR_BUSY_BITS) {
    }

    qmi_hw->m[1].timing = timing;
    // Quad read (0xEB, 6 dummy clocks) and quad write (0x38), all four bits wide.
    qmi_hw->m[1].rfmt = QMI_M0_RFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_PREFIX_WIDTH_LSB |
                        QMI_M0_RFMT_ADDR_WIDTH_VALUE_Q << QMI_M0_RFMT_ADDR_WIDTH_LSB |
                        QMI_M0_RFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_RFMT_SUFFIX_WIDTH_LSB |
                        QMI_M0_RFMT_DUMMY_WIDTH_VALUE_Q << QMI_M0_RFMT_DUMMY_WIDTH_LSB |
                        QMI_M0_RFMT_DATA_WIDTH_VALUE_Q << QMI_M0_RFMT_DATA_WIDTH_LSB |
                        QMI_M0_RFMT_PREFIX_LEN_VALUE_8 << QMI_M0_RFMT_PREFIX_LEN_LSB |
                        6 << QMI_M0_RFMT_DUMMY_LEN_LSB;
    qmi_hw->m[1].rcmd = 0xEB;
    qmi_hw->m[1].wfmt = QMI_M0_WFMT_PREFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_PREFIX_WIDTH_LSB |
                        QMI_M0_WFMT_ADDR_WIDTH_VALUE_Q << QMI_M0_WFMT_ADDR_WIDTH_LSB |
                        QMI_M0_WFMT_SUFFIX_WIDTH_VALUE_Q << QMI_M0_WFMT_SUFFIX_WIDTH_LSB |
                        QMI_M0_WFMT_DUMMY_WIDTH_VALUE_Q << QMI_M0_WFMT_DUMMY_WIDTH_LSB |
                        QMI_M0_WFMT_DATA_WIDTH_VALUE_Q << QMI_M0_WFMT_DATA_WIDTH_LSB |
                        QMI_M0_WFMT_PREFIX_LEN_VALUE_8 << QMI_M0_WFMT_PREFIX_LEN_LSB;
    qmi_hw->m[1].wcmd = 0x38;

    qmi_hw->direct_csr = 0;
    hw_set_bits(&xip_ctrl_hw->ctrl, XIP_CTRL_WRITABLE_M1_BITS);
}

// The interface's timing register for the chip at this system clock.
static uint32_t timingFor(uint32_t clock_hz) {
    // At 200 MHz: divisor 2 (100 MHz), read delay 2. Above 100 MHz the read
    // delay needs one more cycle; divisor 1 is never used over 100 MHz.
    uint32_t divisor = (clock_hz + MAX_SCK_HZ - 1) / MAX_SCK_HZ;
    if (divisor == 1 && clock_hz > 100000000) divisor = 2;
    uint32_t rxdelay = divisor;
    if (clock_hz / divisor > 100000000) rxdelay += 1;
    // Chip select held at most 8 us (the chip's refresh), in units of 64
    // system clocks; released at least 18 ns between transfers.
    const uint32_t period_fs = uint32_t(1000000000000000ull / clock_hz);
    const uint32_t max_select = (125u * 1000000u) / period_fs;
    const uint32_t min_deselect = (18u * 1000000u + (period_fs - 1)) / period_fs - (divisor + 1) / 2;
    return 1u << QMI_M1_TIMING_COOLDOWN_LSB | QMI_M1_TIMING_PAGEBREAK_VALUE_1024 << QMI_M1_TIMING_PAGEBREAK_LSB |
           max_select << QMI_M1_TIMING_MAX_SELECT_LSB | min_deselect << QMI_M1_TIMING_MIN_DESELECT_LSB |
           rxdelay << QMI_M1_TIMING_RXDELAY_LSB | divisor << QMI_M1_TIMING_CLKDIV_LSB;
}

static size_t sizeFromEid(uint8_t eid) {
    // The APS6404L reads EID 0x26 (8 MB); others by its top three bits.
    size_t mb = 1;
    uint8_t size_id = eid >> 5;
    if (size_id == 4) mb = 16;
    else if (eid == 0x26 || size_id == 2 || size_id == 3) mb = 8;
    else if (size_id == 0) mb = 2;
    else if (size_id == 1) mb = 4;
    return mb * 1024 * 1024;
}

void begin() {
    s_tried = board::rev04();
    if (!s_tried) return;  // GPIO 47 is unconnected elsewhere: leave it alone

    const uint32_t timing = timingFor(clock_get_hz(clk_sys));  // flash code: before direct mode
    gpio_set_function(cfg::PIN_PSRAM_CS_N, GPIO_FUNC_XIP_CS1);  // the board pulls it up (10 kOhm)

    // Core 1 is already running (Arduino-Pico starts it before setup()), and
    // may be in flash: park it in RAM while the interface is in direct mode.
    rp2040.idleOtherCore();
    uint32_t irq = save_and_disable_interrupts();
    detectChip(&s_kgd, &s_eid);
    if (s_kgd == KGD_PASS) setUpChip(timing);
    restore_interrupts(irq);
    rp2040.resumeOtherCore();

    if (s_kgd != KGD_PASS) return;
    s_size = sizeFromEid(s_eid);
    // As Arduino-Pico does after changing the timing: a dummy access, and a
    // barrier, before the new settings are relied on.
    volatile uint32_t* first = UNCACHED;
    *first ^= 0xffffffffu;
    *first ^= 0xffffffffu;
    __asm volatile("dsb" ::: "memory");
}

size_t size() { return s_size; }
volatile uint32_t* uncached() { return s_size ? UNCACHED : nullptr; }
uint8_t kgd() { return s_kgd; }
uint8_t eid() { return s_eid; }

void describe(char* out, size_t n) {
    if (!s_tried) snprintf(out, n, "off");
    else if (!s_size) snprintf(out, n, "none");
    else snprintf(out, n, "%uK", unsigned(s_size / 1024));
}

// The pattern test (console `Q`).

// What the test reads and writes: the chip's uncached window, as an array.
struct Window {
    volatile uint32_t* base;
    volatile uint32_t& operator[](uint32_t i) { return base[i]; }
};

static psram_test::Runner* s_runner = nullptr;  // made on the first `Q`
static bool s_running = false;
static uint32_t s_pass_started_ms = 0;
static uint32_t s_errors_printed = 0;  // this pass: the first few get a line each
constexpr uint32_t CHUNK_WORDS = 1024;  // 4 KB a housekeeping pass
constexpr uint32_t ERRORS_PRINTED_PER_PASS = 8;

// MB/s for `bytes` moved in `us`.
static unsigned long mbps100(uint32_t bytes, uint64_t us) {
    return us ? (unsigned long)((uint64_t(bytes) * 100) / us) : 0;  // hundredths of MB/s (bytes per us = MB/s)
}

// Times 1 MB written and read through the uncached window, and read through
// the cached one: tens of milliseconds, with core 0 busy throughout.
static void timeIt() {
    constexpr uint32_t WORDS = 256 * 1024;  // 1 MB
    uint64_t t0 = time_us_64();
    for (uint32_t i = 0; i < WORDS; ++i) UNCACHED[i] = i;
    uint64_t t1 = time_us_64();
    uint32_t sum = 0;
    for (uint32_t i = 0; i < WORDS; ++i) sum += UNCACHED[i];
    // Drop any lines an earlier `Q` left in the cache for this megabyte: the
    // writes above went round the cache, so those would be stale.
    xip_cache_invalidate_range(0x01000000, WORDS * 4);
    uint64_t t2 = time_us_64();
    for (uint32_t i = 0; i < WORDS; ++i) sum += CACHED[i];
    uint64_t t3 = time_us_64();
    uint32_t want = 2 * (uint32_t)((uint64_t(WORDS) * (WORDS - 1) / 2));
    unsigned long w = mbps100(WORDS * 4, t1 - t0), r = mbps100(WORDS * 4, t2 - t1), c = mbps100(WORDS * 4, t3 - t2);
    Serial.printf("PSRAM timing 1 MB: write %lu.%02lu MB/s, read %lu.%02lu MB/s uncached, %lu.%02lu MB/s cached; %s\n",
                  w / 100, w % 100, r / 100, r % 100, c / 100, c % 100, sum == want ? "read back right" : "READ BACK WRONG");
}

void reserve(const char* by) {
    s_reserved_by = by;
    s_running = false;
}

void toggleTest() {
    char what[16];
    describe(what, sizeof what);
    if (!s_size) {
        Serial.printf("PSRAM %s: no test (kgd=%02x eid=%02x)\n", what, s_kgd, s_eid);
        return;
    }
    if (s_reserved_by && !s_running) {
        Serial.printf("PSRAM %s holds %s: no pattern test (it would overwrite it)\n", what, s_reserved_by);
        return;
    }
    if (s_running) {
        s_running = false;
        Serial.printf("PSRAM test stopped: %lu passes, %lu wrong words\n", (unsigned long)s_runner->passes(),
                      (unsigned long)s_runner->errors());
        return;
    }
    Serial.printf("PSRAM %s kgd=%02x eid=%02x\n", what, s_kgd, s_eid);
    Serial.flush();
    timeIt();
    if (!s_runner) s_runner = new psram_test::Runner(uint32_t(s_size / 4));
    s_running = true;
    s_pass_started_ms = millis();
    s_errors_printed = 0;
    Serial.printf("PSRAM test running: every word written and checked, %lu KB a millisecond; Q stops it\n",
                  (unsigned long)(CHUNK_WORDS * 4 / 1024));
}

void service() {
    if (!s_running) return;
    Window mem{UNCACHED};
    bool pass_done = s_runner->step(mem, CHUNK_WORDS, [](const psram_test::Error& e) {
        if (s_errors_printed >= ERRORS_PRINTED_PER_PASS) return;
        ++s_errors_printed;
        Serial.printf("PSRAMERR pass=%lu addr=0x%06lx expected=%08lx got=%08lx diff=%08lx\n",
                      (unsigned long)s_runner->passes(), (unsigned long)e.index * 4, (unsigned long)e.expected,
                      (unsigned long)e.got, (unsigned long)(e.expected ^ e.got));
    });
    if (!pass_done) return;
    uint32_t now = millis();
    Serial.printf("PSRAM pass %lu %s in %lu ms (total wrong %lu)\n", (unsigned long)s_runner->passes(),
                  s_runner->lastPassErrors() ? "WRONG" : "ok", (unsigned long)(now - s_pass_started_ms),
                  (unsigned long)s_runner->errors());
    if (s_runner->lastPassErrors()) Serial.printf("PSRAM pass had %lu wrong words\n", (unsigned long)s_runner->lastPassErrors());
    s_pass_started_ms = now;
    s_errors_printed = 0;
}

void printStats() {
    char what[16];
    describe(what, sizeof what);
    Serial.printf(" psram=%s psram_test=%s psram_passes=%lu psram_errors=%lu", what, s_running ? "on" : "off",
                  (unsigned long)(s_runner ? s_runner->passes() : 0), (unsigned long)(s_runner ? s_runner->errors() : 0));
}

}  // namespace psram
