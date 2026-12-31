/*
 * Copyright (c) 2024 M0110 ZMK Driver
 *
 * SPDX-License-Identifier: MIT
 *
 * Apple M0110/M0110A keyboard converter for ZMK (Zephyr RTOS).
 *
 * This file is the transport half of the driver: it works the two-wire bus,
 * turns key events into ZMK key positions, and owns the power and error
 * handling around both.  Understanding a stream of bytes as key events belongs
 * to m0110_decode.c, which has no I/O in it and is tested on the host by
 * tests/m0110_decode_test.c.  docs/m0110-protocol.md is the specification
 * both are written against.
 *
 * ZMK wants a matrix and this keyboard has none, only 7-bit scancodes over a
 * wire.  The driver invents one: eight columns wide, so a scancode's row is
 * its top bits and its column is its low three.  That width puts the keypad
 * and calc blocks on whole-row boundaries; see M0110_BLOCK_PAD in
 * m0110_decode.h.
 */

#define DT_DRV_COMPAT zmk_input_m0110

#include <zephyr/kernel.h>
#include <zephyr/device.h>
#include <zephyr/drivers/gpio.h>
#include <zephyr/input/input.h>
#include <zephyr/pm/device.h>
#include <zephyr/pm/device_runtime.h>
#include <zephyr/logging/log.h>
#include <zephyr/sys/util.h>
#include <zephyr/irq.h>

#include "input_m0110.h"
#include "m0110_decode.h"

#if IS_ENABLED(CONFIG_ZMK_USB)
#include <zmk/usb.h>
#endif

LOG_MODULE_DECLARE(zmk, CONFIG_ZMK_LOG_LEVEL);

/*
 * True when the board is running off USB bus power.
 *
 * The 5V-boost power-save path below is a battery-life feature only.  While USB
 * supplies the rail there is nothing to save, and cutting it is harmful: the
 * M0110's own MCU loses power, so key presses during an unpowered window are
 * lost rather than delayed.
 */
static inline bool m0110_on_usb_power(void)
{
#if IS_ENABLED(CONFIG_ZMK_USB)
    return zmk_usb_is_powered();
#else
    return false;
#endif
}

/* Width of the virtual matrix; see the top of this file. */
#define M0110_MATRIX_COLUMNS 8

/*
 * Upper bound on virtual matrix rows (see `rows`/`columns` in devicetree,
 * 14 for the M0110A).  Used to size the held-key bitmap that lets the driver
 * force-release stuck keys after a protocol error.
 */
#define M0110_MAX_ROWS      14

/*
 * Key events decoded during one exchange, held until it ends so a protocol
 * error can release the keys already held before the new events apply.  One
 * byte yields at most three events, and the keyboard queues only a couple of
 * transitions, so 16 is never reached in practice.
 */
#define M0110_EVENT_BUFFER  16

/*
 * Caps Lock tap tuning.
 *
 * The locking caps switch is emitted to the host as a synthetic press+release
 * "tap" on each latch/unlatch.  macOS applies a minimum-hold filter to Caps
 * Lock, so a zero-length tap is dropped; CAPS_TAP_DWELL_MS holds the key down
 * long enough for the toggle to be accepted (tunable if a host needs longer).
 * A physically locking switch cannot be re-actuated within a fraction of a
 * second, so any caps event arriving within CAPS_DEBOUNCE_MS of the last
 * accepted toggle is line noise or a reconnect echo and is discarded.
 */
#define CAPS_TAP_DWELL_MS   80
#define CAPS_DEBOUNCE_MS    150

/*
 * Every byte the keyboard sends has bit 0 set: key bytes carry the key code in
 * bits 6-1 with bit 0 set, and the protocol replies (0x7B, 0x79, 0x71, 0x7D,
 * 0x77) are odd too.  A byte with bit 0 clear was misread, so bit 0 is a free
 * one-bit frame check on every byte; see m0110_read_byte().
 */
static inline bool frame_ok(uint8_t wire)
{
    return (wire & 0x01) != 0;
}

/*
 * Serial protocol timing constants, derived from Apple's M0110 technical spec
 * and validated against real hardware.
 *
 * The keyboard always drives the clock.  It sends each bit to the host as
 * ~160 us of clock low then ~180 us of clock high (~340 us a bit), and clocks
 * bits from the host at ~180 us low and ~220 us high.  The per-bit timeouts
 * below are 1000 us, about 4.5-6x those phases, as real-microsecond budgets:
 * the sampling loop reads the GPIO directly (~1 us per poll) instead of
 * reconfiguring the pin each time, so the counters track wall-clock time and
 * must allow for slow specimens, noisy lines and interrupt jitter without
 * timing out mid-byte.
 */
#define CLOCK_LO_WAIT_US    1000  /* Max wait for clock LOW during bit xfer */
#define CLOCK_HI_WAIT_US    1000  /* Max wait for clock HIGH during bit xfer */
#define DATA_HOLD_US        100   /* Hold time after last bit before releasing */
#define REQUEST_WAIT_MS     250   /* Max wait for keyboard to acknowledge command */
#define INIT_DELAY_MS       1000  /* Keyboard boot time after power-on */
#define PAUSE_POLL_MS       200   /* How often a paused thread checks for resume */
#define POWER_CYCLE_OFF_MS  500   /* Rail-off time for a recovery power-cycle */

/*
 * Error-recovery pauses.
 *
 * A failed exchange can leave the keyboard mid-byte or wedged, so we back off
 * before driving the lines again.  No input is read during these pauses (the
 * M0110 only buffers a couple of transitions), so each is kept to what its
 * case needs: one whole byte is ~2.7 ms on the wire (8 bits at ~340 us).  The
 * old blanket 500 ms pause lost half a second of typing on every glitch, and
 * on BLE, where glitches are far more frequent, that was a large part of the
 * perceived unreliability.
 */
#define MIDBYTE_ABORT_MS    10    /* Aborted mid-byte: let the keyboard finish it */
#define ERROR_RECOVER_MS    100   /* Clock never moved: keyboard may be unpowered */
#define INQUIRY_WAIT_MS     500   /* Cap on waiting for an INQUIRY reply (spec: 250) */

/*
 * Upper bound on how long the driver will report a key as held without seeing
 * its "break" byte, when no stuck-key-timeout-ms is given in devicetree.
 *
 * A lost break strands the key down and the *host* auto-repeats it forever.
 * Host auto-repeat is also the only way this keyboard repeats at all, so the
 * timeout must outlast every deliberate hold (holding backspace or an arrow to
 * scroll, a few seconds at most) while still capping how long a stranded key
 * repeats.
 */
#define DEFAULT_STUCK_KEY_TIMEOUT_MS 10000

/* Dedicated thread for the blocking INQUIRY/receive loop */
#define M0110_THREAD_STACK_SIZE 1024
#define M0110_THREAD_PRIORITY   K_PRIO_COOP(10)  /* Cooperative; yields only at sleep points */

/*
 * Immutable device configuration, populated from devicetree at compile time.
 * One instance per input_m0110 node in the devicetree.
 */
struct input_m0110_config {
    struct gpio_dt_spec data_gpio;   /* Bidirectional data line to keyboard */
    struct gpio_dt_spec clock_gpio;  /* Clock line (keyboard-driven, we interrupt on it) */
    struct gpio_dt_spec en_gpio;     /* Optional: 5V boost converter enable pin */
    k_thread_stack_t *stack;         /* Pre-allocated stack for the keyboard thread */
    size_t stack_size;
    uint32_t idle_timeout_ms;        /* Inactivity before entering power-save mode */
    uint32_t peek_interval_ms;       /* How often to wake keyboard during power-save */
    uint32_t stuck_key_timeout_ms;   /* Force-release a key held this long (0 = never) */
    uint32_t recover_timeout_ms;     /* Power-cycle after this long with no reply (0 = never) */
    uint8_t rows;                   /* Virtual matrix row count (14 for M0110A) */
    uint8_t columns;                 /* Virtual matrix column count (8 for M0110A) */
};

/* Mutable runtime state, one instance per device. */
struct input_m0110_data {
    const struct device *dev;        /* Back-pointer for ISR -> device lookup */
    struct k_thread thread;          /* Dedicated keyboard communication thread */
    struct k_sem data_ready;         /* Signaled by clock ISR when keyboard responds */
    struct gpio_callback clock_cb;   /* GPIO interrupt callback for clock line */
    struct m0110_decoder decoder;    /* Wire bytes in, key events out */
    struct m0110_key_event events[M0110_EVENT_BUFFER]; /* Decoded this exchange */
    uint8_t event_count;
    uint8_t peeked_wire;             /* First byte of a sequence read by a power-save peek */
    bool has_peeked_wire;
    uint8_t error;                   /* Last protocol error code (0 = no error) */
    bool enabled;                    /* Scanning active (set by enable/disable API) */
    bool caps_lock_down;             /* Physical locking switch state for dedup */
    bool power_save;                 /* True when 5V boost is off, keyboard unpowered */
    atomic_t pause_request;          /* Reasons set by input_m0110_set_paused() */
    bool paused;                     /* Rail held off for any of those reasons */
    int64_t last_key_time;           /* Uptime (ms) of last key event, for idle timeout */
    int64_t last_reply_time;         /* Uptime (ms) of last valid reply, for recovery */
    int64_t caps_last_ms;            /* Uptime (ms) of last accepted caps toggle (debounce) */
    /*
     * Bitmap of positions currently reported to ZMK as held (bit N of
     * pressed[row] = column N).  release_all_keys() walks this to force a
     * release for every held key when the serial link glitches, so a lost
     * "break" byte can't strand a key down and trigger host auto-repeat.
     */
    uint8_t pressed[M0110_MAX_ROWS];
    /*
     * Uptime (ms) at which each held position was last reported pressed, so
     * release_stuck_keys() can expire one whose "break" byte never arrived.
     */
    uint32_t pressed_at_ms[M0110_MAX_ROWS][M0110_MATRIX_COLUMNS];
};

/*
 * Bus access.  Both lines are open-drain with pull-ups: a side drives a line
 * by pulling it low and lets go by floating it.
 */
enum m0110_line {
    M0110_LINE_CLOCK,
    M0110_LINE_DATA,
};

static const struct gpio_dt_spec *line_spec(const struct device *dev, enum m0110_line line)
{
    const struct input_m0110_config *config = dev->config;

    return (line == M0110_LINE_CLOCK) ? &config->clock_gpio : &config->data_gpio;
}

static inline void line_assert(const struct device *dev, enum m0110_line line)
{
    gpio_pin_configure_dt(line_spec(dev, line), GPIO_OUTPUT_LOW);
}

static inline void line_float(const struct device *dev, enum m0110_line line)
{
    gpio_pin_configure_dt(line_spec(dev, line), GPIO_INPUT | GPIO_PULL_UP);
}

/*
 * Read a line.  The pin is left configured as an input for the whole receive
 * (and during send the keyboard drives clock too), so this is a plain register
 * read, not a reconfigure.  Reconfiguring the pin on every sample (an earlier
 * version) was slow enough that the microsecond busy-wait loops no longer
 * tracked real time and bits could be sampled on the wrong clock phase.
 */
static inline bool line_level(const struct device *dev, enum m0110_line line)
{
    return gpio_pin_get_dt(line_spec(dev, line));
}

static inline void bus_idle(const struct device *dev)
{
    line_float(dev, M0110_LINE_CLOCK);
    line_float(dev, M0110_LINE_DATA);
}

/* The host asks to send by pulling data low and leaving clock to the keyboard. */
static inline void bus_request_to_send(const struct device *dev)
{
    line_float(dev, M0110_LINE_CLOCK);
    line_assert(dev, M0110_LINE_DATA);
}

/* Enable or disable the 5V boost converter via the EN pin (if wired) */
static inline void boost_set(const struct device *dev, bool enable)
{
    const struct input_m0110_config *config = dev->config;
    if (config->en_gpio.port != NULL) {
        gpio_pin_set_dt(&config->en_gpio, enable ? 1 : 0);
    }
}

/* Wait until a line reaches `level`.  Returns 0, or -ETIMEDOUT. */
static int await_line(const struct device *dev, enum m0110_line line,
                      bool level, uint32_t timeout_us)
{
    while (timeout_us > 0) {
        if (line_level(dev, line) == level) {
            return 0;
        }
        k_busy_wait(1);
        timeout_us--;
    }

    return line_level(dev, line) == level ? 0 : -ETIMEDOUT;
}

static int await_clock_low_ms(const struct device *dev, uint32_t timeout_ms)
{
    while (timeout_ms > 0) {
        if (await_line(dev, M0110_LINE_CLOCK, false, 1000) == 0) {
            return 0;
        }
        timeout_ms--;
    }

    return -ETIMEDOUT;
}

/*
 * Clock one byte out to the keyboard, MSB first.  The keyboard drives the
 * clock; the host sets each bit while clock is low and holds it across the
 * high phase.  Returns 0, or a negative errno.
 */
static int m0110_write_byte(const struct device *dev, uint8_t byte)
{
    struct input_m0110_data *drv_data = dev->data;

    drv_data->error = 0;

    bus_request_to_send(dev);

    /* The keyboard may take a while to start clocking. */
    if (await_clock_low_ms(dev, REQUEST_WAIT_MS) != 0) {
        drv_data->error = 1;
        LOG_ERR("m0110 write: keyboard never started clocking");
        k_msleep(ERROR_RECOVER_MS);
        bus_idle(dev);
        return -ETIMEDOUT;
    }

    for (uint8_t mask = 0x80; mask != 0; mask >>= 1) {
        if (await_line(dev, M0110_LINE_CLOCK, false, CLOCK_LO_WAIT_US) != 0) {
            drv_data->error = 3;
            LOG_ERR("m0110 write: clock stalled high mid-byte");
            k_msleep(ERROR_RECOVER_MS);
            bus_idle(dev);
            return -ETIMEDOUT;
        }

        if (byte & mask) {
            line_float(dev, M0110_LINE_DATA);
        } else {
            line_assert(dev, M0110_LINE_DATA);
        }

        if (await_line(dev, M0110_LINE_CLOCK, true, CLOCK_HI_WAIT_US) != 0) {
            drv_data->error = 4;
            LOG_ERR("m0110 write: clock stalled low mid-byte");
            k_msleep(ERROR_RECOVER_MS);
            bus_idle(dev);
            return -ETIMEDOUT;
        }
    }

    /* Hold the last bit for 80-100 us before letting go. */
    k_busy_wait(DATA_HOLD_US);
    bus_idle(dev);

    return 0;
}

/*
 * Read one byte the keyboard is clocking out, MSB first.
 * Returns the byte, or a negative errno if it could not be read intact.
 */
static int m0110_read_byte(const struct device *dev)
{
    struct input_m0110_data *drv_data = dev->data;
    uint8_t byte = 0;

    drv_data->error = 0;

    /*
     * Both lines are keyboard-driven during reception.  Configure them as
     * inputs once here so the bit loop can sample with plain register reads
     * rather than reconfiguring the pin per bit.
     */
    line_float(dev, M0110_LINE_CLOCK);
    line_float(dev, M0110_LINE_DATA);

    if (await_clock_low_ms(dev, REQUEST_WAIT_MS) != 0) {
        drv_data->error = 1;
        LOG_DBG("m0110 read: keyboard never started clocking");
        k_msleep(ERROR_RECOVER_MS);
        bus_idle(dev);
        return -ETIMEDOUT;
    }

    /*
     * The data line is only valid while the clock is LOW.  The keyboard sets
     * the bit up after pulling clock low and is free to change it once clock
     * rises again; m0110_write_byte() above follows the same convention,
     * driving data during the clock-low window.
     *
     * Sampling after the rising edge (an earlier version) raced that
     * transition and intermittently latched the *next* bit's value.  A flip in
     * bit 7 turns a "break" byte into a "make", so ZMK never sees the release,
     * the key stays logically held, and the host's auto-repeat spams it.  That
     * corruption is silent: the byte still decodes to a valid scancode, so it
     * never sets drv_data->error and release_all_keys() never runs.
     *
     * Sample while the clock is still low, then wait for the rising edge.
     */
    for (uint8_t bit_index = 0; bit_index < 8; bit_index++) {
        byte <<= 1;

        if (await_line(dev, M0110_LINE_CLOCK, false, CLOCK_LO_WAIT_US) != 0) {
            drv_data->error = 2;
            LOG_ERR("m0110 read: clock stalled high mid-byte");
            k_msleep(ERROR_RECOVER_MS);
            bus_idle(dev);
            return -ETIMEDOUT;
        }

        /*
         * Latch the bit atomically, and only after re-confirming the clock is
         * still low.
         *
         * The window between seeing clock go low and sampling data is a couple
         * of instructions wide, and it is the one place in the loop where an
         * interrupt corrupts data: if an ISR runs here for longer than the
         * ~160 us clock-low period, the keyboard has moved on to the next bit
         * by the time data is read and the wrong value is latched.  As with
         * the rising-edge race above, the byte still decodes to a plausible
         * scancode, so nothing downstream notices, and a flipped bit 7 turns a
         * release into a press that ZMK then holds forever while the host
         * auto-repeats it.
         *
         * BLE makes this far more likely than USB because the radio raises the
         * interrupt rate: connection events, and especially the CPU-halting
         * flash writes ZMK does when bonding/profile settings change, are the
         * long preemptions that overrun the window.
         *
         * Interrupts are not masked for the *whole* byte (~2.7 ms): the
         * Bluetooth link layer needs its radio interrupts serviced on time or
         * the connection drops, and on nRF the controller's radio ISR may be a
         * zero-latency interrupt that irq_lock() cannot mask anyway.  A ~2 us
         * lock around the latch closes the same race without holding off the
         * radio.
         *
         * Re-reading the clock inside the lock also makes the remaining failure
         * case detectable: if the thread was preempted past the window, the
         * byte is aborted instead of returned corrupted, and the caller's
         * release_all_keys() releases any key the lost byte may have left held.
         */
        unsigned int lock = irq_lock();
        bool still_low = !line_level(dev, M0110_LINE_CLOCK);
        bool bit = still_low && line_level(dev, M0110_LINE_DATA);
        irq_unlock(lock);

        if (!still_low) {
            drv_data->error = 4;
            LOG_ERR("m0110 read: preempted out of bit %d's valid window",
                    7 - bit_index);
            k_msleep(MIDBYTE_ABORT_MS);
            bus_idle(dev);
            return -EIO;
        }

        if (bit) {
            byte |= 1;
        }

        if (await_line(dev, M0110_LINE_CLOCK, true, CLOCK_HI_WAIT_US) != 0) {
            drv_data->error = 3;
            LOG_ERR("m0110 read: clock stalled low mid-byte");
            k_msleep(ERROR_RECOVER_MS);
            bus_idle(dev);
            return -ETIMEDOUT;
        }
    }

    bus_idle(dev);

    /*
     * A byte that fails the frame check was misread (a slipped or mis-sampled
     * bit) and must be discarded rather than decoded into a scancode.  It
     * costs nothing and catches corruption the per-bit timeouts miss.  The
     * byte completed and the lines are idle, so no back-off is needed.
     */
    if (!frame_ok(byte)) {
        drv_data->error = 5;
        LOG_ERR("m0110 read: byte 0x%02x has bit 0 clear, so it was misread", byte);
        return -EBADMSG;
    }

    return byte;
}

/* Send INSTANT and read the answer: the next transition if one is queued. */
static int m0110_read_pending(const struct device *dev)
{
    int reply;

    if (m0110_write_byte(dev, M0110_CMD_INSTANT) < 0) {
        return -EIO;
    }

    reply = m0110_read_byte(dev);
    if (reply >= 0 && reply != M0110_REPLY_NO_EVENT) {
        LOG_DBG("m0110 instant: 0x%02x", reply);
    }

    return reply;
}

/*
 * Send INQUIRY and wait for the keyboard to respond via clock interrupt.
 *
 * INQUIRY tells the keyboard to reply when a key event occurs, or with the
 * no-event byte after 250 ms.  Instead of busy-waiting for the response the
 * driver arms a falling-edge interrupt on the clock line and blocks on a
 * semaphore, so the CPU sleeps until the keyboard pulls clock low to start
 * clocking out its response.
 *
 * The first clock LOW period lasts ~160 us (per Apple's protocol spec), which
 * gives the thread ample time to resume from the semaphore and enter
 * m0110_read_byte() before the first bit's rising edge.
 */
static int m0110_await_transition(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;
    const struct input_m0110_config *config = dev->config;

    if (m0110_write_byte(dev, M0110_CMD_INQUIRY) < 0) {
        return -EIO;
    }

    /* Arm clock interrupt: keyboard pulls clock low when it has data */
    gpio_pin_interrupt_configure_dt(&config->clock_gpio,
                                    GPIO_INT_EDGE_TO_INACTIVE);

    /*
     * Block until the keyboard responds (key event, or its own ~250 ms no-event
     * timeout).  The wait is bounded rather than K_FOREVER: the falling edge is
     * armed a few microseconds after the command is sent, and if it is ever
     * missed (an early response, or an edge that never latched), a forever-wait
     * would leave the keyboard dead until the board is reset.  INQUIRY is
     * specified to answer within 250 ms, so a wait past INQUIRY_WAIT_MS is
     * treated as a failure and the driver resyncs.
     */
    if (k_sem_take(&data->data_ready, K_MSEC(INQUIRY_WAIT_MS)) != 0) {
        gpio_pin_interrupt_configure_dt(&config->clock_gpio, GPIO_INT_DISABLE);
        data->error = 6;
        LOG_WRN("m0110 inquiry: no response within %d ms; resyncing",
                INQUIRY_WAIT_MS);
        bus_idle(dev);
        return -ETIMEDOUT;
    }

    /* Woken by input_m0110_stop, not by keyboard */
    if (!data->enabled) {
        return M0110_REPLY_NO_EVENT;
    }

    /* Clock is already low: read the 8-bit response */
    int response = m0110_read_byte(dev);

    if (response >= 0 && response != M0110_REPLY_NO_EVENT) {
        LOG_DBG("m0110 inquiry: 0x%02x", response);
    }

    return response;
}

/*
 * Move what the decoder has produced into the exchange's event buffer.  Called
 * after every byte: a run of shift bytes keeps a sequence open, and the
 * decoder's own queue is only deep enough for one byte's worth of events.
 */
static void take_decoded_events(struct input_m0110_data *drv_data)
{
    struct m0110_key_event event;

    while (m0110_decoder_next(&drv_data->decoder, &event)) {
        if (drv_data->event_count < ARRAY_SIZE(drv_data->events)) {
            drv_data->events[drv_data->event_count++] = event;
        } else {
            LOG_WRN("m0110: event buffer full, dropping code 0x%02x", event.code);
        }
    }
}

enum m0110_exchange {
    M0110_EXCHANGE_EVENTS,  /* the decoder may hold key events */
    M0110_EXCHANGE_IDLE,    /* the keyboard answered that nothing happened */
    M0110_EXCHANGE_FAILED,  /* the keyboard did not answer intelligibly */
};

/*
 * Read one key transition, however many bytes it takes, into the decoder.
 *
 * The first byte comes from INQUIRY (interrupt-driven, CPU sleeps while
 * waiting), or from a byte a power-save peek already read.  Follow-up bytes
 * of a multi-byte sequence (keypad prefix, shift + keypad) use INSTANT for an
 * immediate answer.  When a follow-up never comes, the decoder is told so and
 * keeps what it can from the partial sequence.
 */
static enum m0110_exchange m0110_collect_sequence(const struct device *dev)
{
    struct input_m0110_data *drv_data = dev->data;
    int reply;

    drv_data->error = 0;

    if (drv_data->has_peeked_wire) {
        reply = drv_data->peeked_wire;
        drv_data->has_peeked_wire = false;
    } else {
        reply = m0110_await_transition(dev);

        if (reply < 0) {
            m0110_decoder_interrupted(&drv_data->decoder);
            take_decoded_events(drv_data);
            return M0110_EXCHANGE_FAILED;
        }

        if (reply == M0110_REPLY_NO_EVENT) {
            return M0110_EXCHANGE_IDLE;
        }
    }

    for (;;) {
        enum m0110_decode_result result =
            m0110_decoder_feed(&drv_data->decoder, (uint8_t)reply);

        take_decoded_events(drv_data);

        if (result != M0110_DECODE_WANT_BYTE) {
            return M0110_EXCHANGE_EVENTS;
        }

        reply = m0110_read_pending(dev);

        if (reply < 0) {
            m0110_decoder_interrupted(&drv_data->decoder);
            take_decoded_events(drv_data);
            return M0110_EXCHANGE_FAILED;
        }

        if (reply == M0110_REPLY_NO_EVENT) {
            m0110_decoder_interrupted(&drv_data->decoder);
            take_decoded_events(drv_data);
            return M0110_EXCHANGE_EVENTS;
        }
    }
}

/*
 * Report one position the way ZMK's zmk,matrix-input chosen expects: column on
 * ABS_X, row on ABS_Y, then the pressed state as the synchronising event.
 */
static void report_position(const struct device *dev, uint8_t row, uint8_t col, bool pressed)
{
    input_report_abs(dev, INPUT_ABS_X, col, false, K_FOREVER);
    input_report_abs(dev, INPUT_ABS_Y, row, false, K_FOREVER);
    input_report_key(dev, INPUT_BTN_TOUCH, pressed, true, K_FOREVER);
}

/*
 * Force-release every key the driver currently believes is held.
 *
 * The M0110 sends a distinct "make" byte on press and "break" byte on
 * release.  If a break byte is lost or corrupted on the wire, ZMK never sees
 * the release, so the host's key-repeat engages and the keyboard spams the
 * last key pressed.  Calling this whenever a low-level protocol error is
 * detected bounds how long a dropped break can strand a key to a single
 * polling cycle.
 */
static void release_all_keys(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;
    const struct input_m0110_config *config = dev->config;


    for (uint8_t row = 0; row < config->rows && row < M0110_MAX_ROWS; row++) {
        uint8_t held = data->pressed[row];

        if (!held) {
            continue;
        }

        for (uint8_t col = 0; col < config->columns; col++) {
            if (held & BIT(col)) {
                LOG_WRN("Protocol error: force-releasing stuck key row=%d col=%d",
                        row, col);
                report_position(dev, row, col, false);
            }
        }
        data->pressed[row] = 0;
    }
}

/*
 * Force-release any key that has been held implausibly long.
 *
 * release_all_keys() only fires when the driver detects a protocol error.
 * Corruption that passes every check (a mis-sampled bit 7 that still frames
 * correctly and still names a real key) turns a release into a press that
 * nothing detects.  ZMK then holds that key waiting for a break byte that
 * never arrives, and the host auto-repeats the character indefinitely.
 *
 * Host auto-repeat is the only repeat this keyboard has, and holding backspace
 * or an arrow to scroll is a legitimate multi-second hold that must not be cut
 * short.  stuck-key-timeout-ms therefore defaults well above any deliberate
 * hold, so a stranded key repeats for a bounded burst instead of until the
 * keyboard is unplugged.  Set it to 0 in devicetree to disable.
 *
 * Called once per keyboard-thread iteration.  INQUIRY answers within ~250 ms
 * even when nothing is pressed, so the check runs at least that often.
 */
static void release_stuck_keys(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;
    const struct input_m0110_config *config = dev->config;

    if (config->stuck_key_timeout_ms == 0) {
        return;
    }

    uint32_t now = k_uptime_get_32();

    for (uint8_t row = 0; row < config->rows && row < M0110_MAX_ROWS; row++) {
        uint8_t held = data->pressed[row];

        if (!held) {
            continue;
        }

        for (uint8_t col = 0; col < config->columns; col++) {
            if (!(held & BIT(col))) {
                continue;
            }

            if ((now - data->pressed_at_ms[row][col]) >
                config->stuck_key_timeout_ms) {
                LOG_WRN("Stuck key: releasing row=%d col=%d held for %u ms",
                        row, col, now - data->pressed_at_ms[row][col]);
                data->pressed[row] &= ~BIT(col);
                report_position(dev, row, col, false);
            }
        }
    }
}

/* Report one decoded key event through the input subsystem */
static void report_key_event(const struct device *dev,
                             const struct m0110_key_event *event)
{
    struct input_m0110_data *data = dev->data;
    const struct input_m0110_config *config = dev->config;

    bool pressed = !event->released;
    uint8_t code = event->code;

    /* Convert scancode to row/column */
    uint8_t row = code / M0110_MATRIX_COLUMNS;
    uint8_t col = code % M0110_MATRIX_COLUMNS;

    if (row >= config->rows || col >= config->columns) {
        LOG_WRN("Invalid scancode 0x%02x (row=%d, col=%d)", code, row, col);
        return;
    }

    /*
     * Special handling for locking Caps Lock key:
     * The M0110 has a physically locking caps lock switch that sends a make
     * code when it latches and a break code when it releases.  The OS only
     * toggles on a key *press*, so we send a dwelled tap (press, hold,
     * release) on each state transition.
     *
     * The toggle is guarded by a time debounce (CAPS_DEBOUNCE_MS), which drops
     * impossibly-fast repeats from line noise or reconnect echoes (the old
     * "random caps on BLE"), and by a switch-state check, which drops
     * same-direction duplicates and lets the tracker resync after a dropped
     * make/break byte.
     */
    if (code == M0110_CODE_CAPS_LOCK) {
        int64_t now = k_uptime_get();

        if ((now - data->caps_last_ms) < CAPS_DEBOUNCE_MS) {
            /*
             * Too soon after the last accepted toggle for a real locking-switch
             * actuation, so this is line noise or a reconnect echo.  Discard
             * without touching state.
             */
            LOG_WRN("Caps Lock: ignoring bounce/echo %dms after toggle",
                    (int)(now - data->caps_last_ms));
        } else if (pressed != data->caps_lock_down) {
            data->caps_lock_down = pressed;
            data->caps_last_ms = now;
            LOG_DBG("Caps Lock %s: sending tap", pressed ? "lock" : "unlock");
            /*
             * Tap with a dwell so macOS's caps-lock hold-filter accepts it:
             * press, hold CAPS_TAP_DWELL_MS, release.  This runs on the
             * keyboard thread and the M0110 buffers transitions until the next
             * INQUIRY, so the only cost is a brief latency on the key pressed
             * immediately after caps, with no lost input.
             */
            report_position(dev, row, col, true);   /* press */
            k_msleep(CAPS_TAP_DWELL_MS);
            report_position(dev, row, col, false);  /* release */
        } else {
            /* Same switch state as last time (a reconnect echo, or a resync
             * after a dropped make/break byte), so no toggle. */
            LOG_DBG("Caps Lock %s: duplicate parity ignored",
                    pressed ? "lock" : "unlock");
        }
    } else {
        LOG_DBG("Key %s: scancode=0x%02x row=%d col=%d",
                pressed ? "press" : "release", code, row, col);
        /*
         * Remember which positions are held so release_all_keys() can clean
         * up if the link glitches.  (Caps Lock is emitted as a momentary tap
         * above, so it is deliberately never recorded here.)
         */
        if (row < M0110_MAX_ROWS) {
            /*
             * A make for a key we already believe is held is proof that its
             * break byte was lost: a real key cannot be pressed twice without
             * an intervening release.  Emit the missing release first so the
             * host's auto-repeat stops and ZMK's position state stays in step,
             * instead of stacking a second press on the stranded one.
             */
            if (pressed && (data->pressed[row] & BIT(col))) {
                LOG_WRN("Lost break for row=%d col=%d; synthesising release",
                        row, col);
                report_position(dev, row, col, false);
            }

            if (pressed) {
                data->pressed[row] |= BIT(col);
                data->pressed_at_ms[row][col] = k_uptime_get_32();
            } else {
                data->pressed[row] &= ~BIT(col);
            }
        }
        report_position(dev, row, col, pressed);
    }
}

/*
 * Both lines are held low while the rail is off so the pull-ups cannot keep
 * the M0110's MCU half-powered through its I/O pins.
 */
static void rail_off(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;

    release_all_keys(dev);
    m0110_decoder_reset(&data->decoder);
    data->event_count = 0;
    data->has_peeked_wire = false;

    boost_set(dev, false);
    line_assert(dev, M0110_LINE_CLOCK);
    line_assert(dev, M0110_LINE_DATA);
}

/* The bus is released first so the keyboard boots with it idle. */
static void rail_on(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;

    bus_idle(dev);
    boost_set(dev, true);
    k_msleep(INIT_DELAY_MS); /* wait for M0110 MCU to boot */

    k_sem_reset(&data->data_ready);
    data->last_key_time = k_uptime_get();
    data->last_reply_time = data->last_key_time;
}

/*
 * Power-cycle the keyboard, which has the same effect as unplugging the
 * battery.  A browned-out or wedged M0110 stops answering every command and
 * recovers only from a fresh power-on.
 */
static void m0110_power_cycle(const struct device *dev)
{
    const struct input_m0110_config *config = dev->config;

    LOG_WRN("M0110 gave no reply for %u ms: power-cycling it",
            config->recover_timeout_ms);

    rail_off(dev);
    k_msleep(POWER_CYCLE_OFF_MS);
    rail_on(dev);
}

void input_m0110_set_paused(const struct device *dev, enum input_m0110_pause reason, bool paused)
{
    struct input_m0110_data *data = dev->data;

    if (paused) {
        atomic_or(&data->pause_request, reason);
    } else {
        atomic_and(&data->pause_request, ~reason);
    }
}

/* Returns true while the rail is held off and the thread should do nothing. */
static bool m0110_check_pause(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;
    const struct input_m0110_config *config = dev->config;
    bool want = atomic_get(&data->pause_request) != 0 && config->en_gpio.port != NULL;

    if (want && !data->paused) {
        LOG_INF("Turning the M0110 off");
        rail_off(dev);
        data->power_save = false;
        data->paused = true;
    } else if (!want && data->paused) {
        LOG_INF("Turning the M0110 back on");
        rail_on(dev);
        data->paused = false;
    }

    return data->paused;
}

/* GPIO ISR: clock falling edge means the keyboard is starting a response */
static void m0110_clock_isr(const struct device *port,
                            struct gpio_callback *cb,
                            uint32_t pins)
{
    struct input_m0110_data *data = CONTAINER_OF(cb, struct input_m0110_data,
                                                 clock_cb);
    const struct input_m0110_config *config = data->dev->config;

    /* Disable interrupt during data reception */
    gpio_pin_interrupt_configure_dt(&config->clock_gpio, GPIO_INT_DISABLE);

    /* Wake the keyboard thread */
    k_sem_give(&data->data_ready);
}

/*
 * Keyboard thread (replaces the old polling work handler).
 *
 * Normal mode: sends INQUIRY, sleeps until the keyboard responds (or its
 * 250 ms no-event reply), reads the transition, reports any key events, and
 * loops.
 *
 * Power-save mode (when EN GPIO is wired): after idle_timeout_ms with no key
 * activity, the 5V boost is disabled and the M0110 keyboard powers off.  The
 * thread then periodically re-enables 5V, waits for the keyboard to boot,
 * sends a quick INSTANT to check for activity, and powers back down if idle.
 */
static void m0110_thread_fn(void *p1, void *p2, void *p3)
{
    const struct device *dev = p1;
    struct input_m0110_data *data = dev->data;
    const struct input_m0110_config *config = dev->config;

    ARG_UNUSED(p2);
    ARG_UNUSED(p3);

    while (1) {
        if (!data->enabled) {
            k_msleep(100);
            continue;
        }

        if (m0110_check_pause(dev)) {
            k_msleep(PAUSE_POLL_MS);
            continue;
        }

        /*
         * Power-save mode: 5V boost is off, M0110 is unpowered.
         * Periodically wake the keyboard to check for activity.
         */
        if (data->power_save) {
            /*
             * USB arrived while we were power-saving: restore the rail for good
             * and stop peeking, so no further key presses can be lost.
             */
            if (m0110_on_usb_power()) {
                boost_set(dev, true);
                k_msleep(INIT_DELAY_MS); /* wait for M0110 MCU to boot */
                data->power_save = false;
                data->last_key_time = k_uptime_get();
                data->last_reply_time = data->last_key_time;
                k_sem_reset(&data->data_ready);
                LOG_INF("M0110 on USB power: leaving power-save");
                continue;
            }

            boost_set(dev, true);
            k_msleep(INIT_DELAY_MS); /* wait for M0110 MCU to boot */

            int peek = m0110_read_pending(dev);

            if (peek >= 0 && peek != M0110_REPLY_NO_EVENT) {
                /* Key detected: exit power save */
                data->power_save = false;
                data->last_key_time = k_uptime_get();
                data->last_reply_time = data->last_key_time;
                k_sem_reset(&data->data_ready);
                data->peeked_wire = (uint8_t)peek; /* starts the next sequence */
                data->has_peeked_wire = true;
                LOG_INF("M0110 wake: key activity detected");
            } else {
                /* Still idle: power down and sleep */
                boost_set(dev, false);
                k_msleep(config->peek_interval_ms);
            }
            continue;
        }

        /* Normal mode: INQUIRY-based, CPU sleeps between events */
        enum m0110_exchange outcome = m0110_collect_sequence(dev);

        /*
         * A low-level protocol error during this exchange means we may have
         * missed a key-release byte.  Force-release everything so a dropped
         * "break" can't leave a key stuck (which the host would auto-repeat).
         */
        if (data->error) {
            release_all_keys(dev);
        }

        /* Bound how long any key can stay held without its break byte. */
        release_stuck_keys(dev);

        /* Any valid reply, NULL included, means the keyboard is alive. */
        if (outcome != M0110_EXCHANGE_FAILED) {
            data->last_reply_time = k_uptime_get();
        } else if (config->en_gpio.port != NULL && config->recover_timeout_ms != 0 &&
                   k_uptime_get() - data->last_reply_time >
                       (int64_t)config->recover_timeout_ms) {
            m0110_power_cycle(dev);
            continue;
        }

        for (uint8_t i = 0; i < data->event_count; i++) {
            data->last_key_time = k_uptime_get();
            report_key_event(dev, &data->events[i]);
        }
        data->event_count = 0;

        if (outcome == M0110_EXCHANGE_IDLE && config->en_gpio.port != NULL &&
            config->idle_timeout_ms != 0) {
            /* Genuine no-event reply: check whether we've been idle long
             * enough to power down (errors don't count toward idle).
             * Never power down while USB supplies the rail; see
             * m0110_on_usb_power().  An idle timeout of 0 disables
             * power-save entirely. */
            int64_t idle_ms = k_uptime_get() - data->last_key_time;
            if (!m0110_on_usb_power() &&
                idle_ms > (int64_t)config->idle_timeout_ms) {
                LOG_INF("M0110 idle timeout (%u ms): disabling 5V boost",
                        config->idle_timeout_ms);
                boost_set(dev, false);
                data->power_save = true;
            }
        }
    }
}

/* Start scanning */
static int input_m0110_start(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;

    k_sem_reset(&data->data_ready);
    data->enabled = true;
    data->power_save = false;
    data->last_key_time = k_uptime_get();
    data->last_reply_time = data->last_key_time;
    boost_set(dev, !data->paused);

    return 0;
}

/* Stop scanning */
static int input_m0110_stop(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;
    const struct input_m0110_config *config = dev->config;

    data->enabled = false;
    gpio_pin_interrupt_configure_dt(&config->clock_gpio, GPIO_INT_DISABLE);

    /* Wake the thread so it sees enabled=false */
    k_sem_give(&data->data_ready);

    return 0;
}

#if IS_ENABLED(CONFIG_PM_DEVICE)
/* ZMK resumes the matrix device once the physical layout is selected. */
static int input_m0110_pm_action(const struct device *dev, enum pm_device_action action)
{
    switch (action) {
    case PM_DEVICE_ACTION_RESUME:
        return input_m0110_start(dev);
    case PM_DEVICE_ACTION_SUSPEND:
        return input_m0110_stop(dev);
    default:
        return -ENOTSUP;
    }
}
#endif

/* Device initialization */
static int input_m0110_init(const struct device *dev)
{
    struct input_m0110_data *data = dev->data;
    const struct input_m0110_config *config = dev->config;
    int ret;

    data->dev = dev;
    m0110_decoder_reset(&data->decoder);
    data->event_count = 0;
    data->peeked_wire = 0;
    data->has_peeked_wire = false;
    data->error = 0;
    data->enabled = false;
    data->caps_lock_down = false;
    data->power_save = false;
    atomic_set(&data->pause_request, 0);
    data->paused = false;
    data->last_key_time = 0;
    data->last_reply_time = 0;
    data->caps_last_ms = 0;

    for (uint8_t i = 0; i < M0110_MAX_ROWS; i++) {
        data->pressed[i] = 0;
        for (uint8_t j = 0; j < M0110_MATRIX_COLUMNS; j++) {
            data->pressed_at_ms[i][j] = 0;
        }
    }

    k_sem_init(&data->data_ready, 0, 1);

    /* Configure GPIO pins */
    if (!gpio_is_ready_dt(&config->data_gpio)) {
        LOG_ERR("Data GPIO not ready");
        return -ENODEV;
    }

    if (!gpio_is_ready_dt(&config->clock_gpio)) {
        LOG_ERR("Clock GPIO not ready");
        return -ENODEV;
    }

    ret = gpio_pin_configure_dt(&config->data_gpio, GPIO_INPUT | GPIO_PULL_UP);
    if (ret < 0) {
        LOG_ERR("Failed to configure data GPIO: %d", ret);
        return ret;
    }

    ret = gpio_pin_configure_dt(&config->clock_gpio, GPIO_INPUT | GPIO_PULL_UP);
    if (ret < 0) {
        LOG_ERR("Failed to configure clock GPIO: %d", ret);
        return ret;
    }

    /* Configure optional EN GPIO for 5V boost power management */
    if (config->en_gpio.port != NULL) {
        if (!gpio_is_ready_dt(&config->en_gpio)) {
            LOG_ERR("EN GPIO not ready");
            return -ENODEV;
        }
        ret = gpio_pin_configure_dt(&config->en_gpio, GPIO_OUTPUT_ACTIVE);
        if (ret < 0) {
            LOG_ERR("Failed to configure EN GPIO: %d", ret);
            return ret;
        }
        LOG_INF("5V boost EN pin configured (idle timeout: %u ms)",
                config->idle_timeout_ms);
    }

    /* Configure clock GPIO interrupt callback (not yet enabled) */
    gpio_init_callback(&data->clock_cb, m0110_clock_isr,
                       BIT(config->clock_gpio.pin));
    ret = gpio_add_callback_dt(&config->clock_gpio, &data->clock_cb);
    if (ret < 0) {
        LOG_ERR("Failed to add clock GPIO callback: %d", ret);
        return ret;
    }

    /* Initialize to idle state */
    bus_idle(dev);

    /* Wait for keyboard to initialize */
    k_msleep(INIT_DELAY_MS);

    /* Start the keyboard thread */
    k_thread_create(&data->thread, config->stack, config->stack_size,
                    m0110_thread_fn, (void *)dev, NULL, NULL,
                    M0110_THREAD_PRIORITY, 0, K_NO_WAIT);
    k_thread_name_set(&data->thread, "m0110");

    LOG_INF("M0110 keyboard driver initialized (interrupt-driven)");

#if IS_ENABLED(CONFIG_PM_DEVICE)
    pm_device_init_suspended(dev);
#if IS_ENABLED(CONFIG_PM_DEVICE_RUNTIME)
    pm_device_runtime_enable(dev);
#endif
#else
    input_m0110_start(dev);
#endif

    return 0;
}

/* Device instantiation macro */
#define INPUT_M0110_INIT(n)                                                    \
    K_THREAD_STACK_DEFINE(m0110_stack_##n, M0110_THREAD_STACK_SIZE);            \
    static struct input_m0110_data input_m0110_data_##n;                        \
                                                                               \
    static const struct input_m0110_config input_m0110_config_##n = {          \
        .data_gpio = GPIO_DT_SPEC_INST_GET(n, data_gpios),                     \
        .clock_gpio = GPIO_DT_SPEC_INST_GET(n, clock_gpios),                   \
        .en_gpio = COND_CODE_1(DT_INST_NODE_HAS_PROP(n, en_gpios),            \
                               (GPIO_DT_SPEC_INST_GET(n, en_gpios)),           \
                               ({.port = NULL})),                              \
        .stack = m0110_stack_##n,                                               \
        .stack_size = M0110_THREAD_STACK_SIZE,                                  \
        .idle_timeout_ms = DT_INST_PROP(n, idle_timeout_ms),                   \
        .peek_interval_ms = DT_INST_PROP(n, peek_interval_ms),                \
        .stuck_key_timeout_ms = DT_INST_PROP_OR(n, stuck_key_timeout_ms,       \
                                    DEFAULT_STUCK_KEY_TIMEOUT_MS),             \
        .recover_timeout_ms = DT_INST_PROP(n, recover_timeout_ms),             \
        .rows = DT_INST_PROP(n, rows),                                         \
        .columns = DT_INST_PROP(n, columns),                                   \
    };                                                                         \
                                                                               \
    PM_DEVICE_DT_INST_DEFINE(n, input_m0110_pm_action);                        \
                                                                               \
    DEVICE_DT_INST_DEFINE(n, input_m0110_init, PM_DEVICE_DT_INST_GET(n),       \
                          &input_m0110_data_##n,                               \
                          &input_m0110_config_##n,                             \
                          POST_KERNEL,                                         \
                          CONFIG_INPUT_INIT_PRIORITY,                          \
                          NULL);

DT_INST_FOREACH_STATUS_OKAY(INPUT_M0110_INIT)
