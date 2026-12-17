// supervisor.h -- CH32 power supervisor state machine. Pure logic (no
// hardware), so the firmware and sim/sim.c share it.

#ifndef SUPERVISOR_H
#define SUPERVISOR_H

#include <stdint.h>

#define SUP_TICK_MS                    5
#define SUP_DEBOUNCE_MS               30
#define SUP_GESTURE_MAX_GAP_MS      2000   // max gap between power-on presses
#define SUP_GESTURE_PRESS_COUNT        5
#define SUP_ACK_PULSE_MS             100
#define SUP_VBAT_SETTLE_MS           100
#define SUP_VBAT_OFF_BEFORE_3V3_MS    50
#define SUP_FAILSAFE_HOLD_MS        8000   // hold button this long to force power off
#define SUP_SHUTDOWN_DOUBLE_EDGE_MS  600   // two ready edges this close = "cut power"
                                           // (RP: SHUTDOWN_EDGE_WINDOW_MS, must match)
#define SUP_BOOT_GRACE_MS          10000   // no sleep this soon after reset (debug window)
#define SUP_BRIDGE_DETECT_TICKS        5   // same RT_EN reading this many loops = decided

// Wake report: the boot ack (VBAT up) is stretched to say how many times the
// chip woke from standby since the last power-on. The RP times it.
//   ack = SUP_WAKE_REPORT_BASE_MS + SUP_WAKE_REPORT_MS_PER_WAKE * wakes
// Base 150 (not 100) so the RP can tell this firmware from an older one.
// 1 = it slept and the first power-on press woke it. 0 = it never slept.
#define SUP_WAKE_REPORT_BASE_MS      150
#define SUP_WAKE_REPORT_MS_PER_WAKE   20
#define SUP_WAKE_REPORT_MAX          100   // reported as "100 or more"

typedef enum {
    SUP_OFF,             // rails down, watching for the power-on gesture
    SUP_WAIT_OLED,       // 3V3 up, waiting for the RP's "OLED ready" edge
    SUP_VBAT_ACK,        // VBAT up, sending the ack pulse
    SUP_ON,              // fully powered
    SUP_SHUTDOWN         // dropping rails in order
} supervisor_state_t;

typedef struct {
    uint8_t  button_pressed;     // select button is physically down
    uint8_t  ready_line_high;    // RP is driving PC1 high
    uint32_t now_ms;
} supervisor_inputs_t;

typedef struct {
    uint8_t mirror_line;         // PA1 -> RP GP11: debounced button level OR ack pulse
    uint8_t vbat_enable;         // PC2 -> AP3015 SHDN (VBAT, OLED panel)
    uint8_t rail_3v3_enable;     // PC4 -> RT9013 EN (3V3, RP + OLED logic)
} supervisor_outputs_t;

typedef struct {
    supervisor_state_t   state;
    supervisor_outputs_t out;

    uint8_t  button_raw;
    uint8_t  button_debounced;
    uint8_t  ready_line_previous;
    uint32_t button_raw_changed_at;
    uint32_t button_pressed_at;
    uint32_t state_entered_at;
    uint32_t ack_pulse_started_at;
    uint32_t last_gesture_press_at;
    uint8_t  gesture_press_count;
    uint8_t  ack_pulse_active;
    uint32_t ack_pulse_ms;            // length of the current ack pulse
    uint8_t  vbat_ack_sent;
    uint8_t  ready_edge_pending;      // one ready edge seen while ON, waiting for a second
    uint32_t ready_edge_at;
    uint8_t  ready_edge_handled;      // the pending edge was already used as the boot handshake

    // Standby gate (see supervisor_should_enter_standby).
    uint8_t  rail_bridged;            // RT_EN solder bridge: 3V3 can't be turned off
    uint8_t  sleep_disabled;          // button held at power-on: stay flashable
    uint8_t  enable_read_high_ticks;  // PC4 read high this many loops in a row (rail off)
    uint8_t  enable_read_low_ticks;   // ... read low

    uint8_t  standby_wakes;           // wakes from standby since the last boot ack (saturates)
} supervisor_t;

// start_on: 3V3 is already live (RT_EN bridged on the bench), skip the gesture.
// It also counts as "bridged" until PC4 reads low while off.
// The caller sets sup->sleep_disabled if the button was held at power-on.
static void supervisor_init(supervisor_t *sup, uint8_t start_on)
{
    uint8_t *bytes = (uint8_t*)sup;
    for (uint8_t i = 0; i < sizeof(*sup); i++) bytes[i] = 0;

    sup->rail_bridged = start_on;
    if (start_on) {
        sup->state = SUP_WAIT_OLED;
        sup->out.rail_3v3_enable = 1;
    } else {
        sup->state = SUP_OFF;
    }
}

static void supervisor_enter_state(supervisor_t *sup, supervisor_state_t new_state, uint32_t now)
{
    sup->state = new_state;
    sup->state_entered_at = now;
}

static void supervisor_start_ack_pulse(supervisor_t *sup, uint32_t now, uint32_t length_ms)
{
    sup->ack_pulse_active = 1;
    sup->ack_pulse_started_at = now;
    sup->ack_pulse_ms = length_ms;
}

// Boot ack length for the wake report (see SUP_WAKE_REPORT_BASE_MS).
static uint32_t supervisor_wake_report_ms(uint8_t wakes)
{
    if (wakes > SUP_WAKE_REPORT_MAX) wakes = SUP_WAKE_REPORT_MAX;
    return SUP_WAKE_REPORT_BASE_MS + (uint32_t)SUP_WAKE_REPORT_MS_PER_WAKE * wakes;
}

static void supervisor_tick(supervisor_t *sup, const supervisor_inputs_t *in)
{
    uint32_t now = in->now_ms;

    // Debounce the button and detect a clean press.
    if (in->button_pressed != sup->button_raw) {
        sup->button_raw = in->button_pressed;
        sup->button_raw_changed_at = now;
    }
    uint8_t button_press_edge = 0;
    if ((now - sup->button_raw_changed_at) >= SUP_DEBOUNCE_MS &&
        sup->button_debounced != sup->button_raw) {
        sup->button_debounced = sup->button_raw;
        if (sup->button_debounced) {
            button_press_edge = 1;
            sup->button_pressed_at = now;
        }
    }

    // Ready line (PC1) is edge-triggered only: a line left high must not be
    // re-read as the next message. One edge at boot = "OLED ready"; two edges
    // within SUP_SHUTDOWN_DOUBLE_EDGE_MS while ON = "cut power"; one lone edge
    // while ON = RP rebooted (e.g. USB reflash), so just ack it.
    uint8_t ready_rising_edge = (in->ready_line_high && !sup->ready_line_previous);
    sup->ready_line_previous = in->ready_line_high;

    if (sup->ack_pulse_active && (now - sup->ack_pulse_started_at) >= sup->ack_pulse_ms)
        sup->ack_pulse_active = 0;

    // Failsafe: long hold forces power off even if the RP is hung.
    if (sup->state != SUP_OFF && sup->state != SUP_SHUTDOWN &&
        sup->button_debounced && (now - sup->button_pressed_at) >= SUP_FAILSAFE_HOLD_MS) {
        sup->out.vbat_enable = 0;
        supervisor_enter_state(sup, SUP_SHUTDOWN, now);
        return;
    }

    // Shutdown request: two ready edges within SUP_SHUTDOWN_DOUBLE_EDGE_MS.
    // Honoured in any powered state, like the failsafe, so a CH32 that is out
    // of step with the RP (e.g. still in WAIT_OLED) still cuts power.
    // WAIT_OLED takes the first edge as "OLED ready" at once (no boot delay)
    // and marks it handled; ON only acts on a lone edge (ready_lone_edge)
    // once the window has closed: an RP reboot, so ack it.
    uint8_t ready_lone_edge = 0;
    if (sup->state != SUP_OFF && sup->state != SUP_SHUTDOWN) {
        if (sup->ready_edge_pending && (now - sup->ready_edge_at) > SUP_SHUTDOWN_DOUBLE_EDGE_MS) {
            sup->ready_edge_pending = 0;
            ready_lone_edge = !sup->ready_edge_handled;
            sup->ready_edge_handled = 0;
        }
        if (ready_rising_edge) {
            if (sup->ready_edge_pending) {             // second edge inside the window
                sup->ready_edge_pending = 0;
                sup->out.vbat_enable = 0;              // panel power off first
                supervisor_enter_state(sup, SUP_SHUTDOWN, now);
                return;
            }
            sup->ready_edge_pending = 1;
            sup->ready_edge_handled = 0;
            sup->ready_edge_at = now;
        }
    }

    switch (sup->state) {

    case SUP_OFF:
        if (button_press_edge) {
            if (sup->gesture_press_count && (now - sup->last_gesture_press_at) <= SUP_GESTURE_MAX_GAP_MS)
                sup->gesture_press_count++;
            else
                sup->gesture_press_count = 1;
            sup->last_gesture_press_at = now;

            if (sup->gesture_press_count >= SUP_GESTURE_PRESS_COUNT) {
                sup->gesture_press_count = 0;
                sup->out.rail_3v3_enable = 1;          // RP starts booting
                supervisor_enter_state(sup, SUP_WAIT_OLED, now);
            }
        }
        break;

    case SUP_WAIT_OLED:
        if (ready_rising_edge) {                       // "OLED ready" (a second edge soon = shutdown)
            sup->ready_edge_handled = 1;
            sup->out.vbat_enable = 1;
            sup->vbat_ack_sent = 0;
            supervisor_enter_state(sup, SUP_VBAT_ACK, now);
        }
        break;

    case SUP_VBAT_ACK:
        if (!sup->vbat_ack_sent) {
            if ((now - sup->state_entered_at) >= SUP_VBAT_SETTLE_MS) {
                supervisor_start_ack_pulse(sup, now, supervisor_wake_report_ms(sup->standby_wakes));
                sup->standby_wakes = 0;                // reported: count afresh for the next off period
                sup->vbat_ack_sent = 1;
            }
        } else if (!sup->ack_pulse_active) {
            supervisor_enter_state(sup, SUP_ON, now);
        }
        break;

    case SUP_ON:
        if (ready_lone_edge)                           // RP rebooted (e.g. USB reflash): ack it
            supervisor_start_ack_pulse(sup, now, SUP_ACK_PULSE_MS);
        break;

    case SUP_SHUTDOWN:
        if ((now - sup->state_entered_at) >= SUP_VBAT_OFF_BEFORE_3V3_MS) {
            sup->out.rail_3v3_enable = 0;
            sup->ack_pulse_active = 0;
            sup->gesture_press_count = 0;
            sup->ready_edge_pending = 0;
            sup->ready_edge_handled = 0;
            supervisor_enter_state(sup, SUP_OFF, now);
        }
        break;
    }

    // Mirror line = button level while the RP is powered (so it can time
    // holds), plus ack pulses.
    uint8_t rp_powered = (sup->state != SUP_OFF && sup->state != SUP_SHUTDOWN);
    sup->out.mirror_line = sup->ack_pulse_active || (rp_powered && sup->button_debounced);
}

// Standby disables SWIO, so a chip that sleeps right after reset can't be
// reflashed. Only sleep when off, idle, and past the boot grace period.
static uint8_t supervisor_may_sleep(const supervisor_t *sup, uint32_t now)
{
    if (now < SUP_BOOT_GRACE_MS)                          return 0;
    if (sup->state != SUP_OFF)                            return 0;
    if (sup->button_raw || sup->button_debounced)         return 0;
    if (sup->gesture_press_count &&
        (now - sup->last_gesture_press_at) <= SUP_GESTURE_MAX_GAP_MS) return 0;
    return 1;
}

// Call every loop after supervisor_tick. While the rail is off PC4 is a
// pulled-down input, so reading it high means the RT_EN bridge is fitted.
// reads_high is ignored while the rail is on (we're driving PC4 then).
static void supervisor_note_rt_en(supervisor_t *sup, uint8_t reads_high)
{
    if (sup->out.rail_3v3_enable) {
        sup->enable_read_high_ticks = sup->enable_read_low_ticks = 0;
        return;
    }
    if (reads_high) {
        sup->enable_read_low_ticks = 0;
        if (sup->enable_read_high_ticks < SUP_BRIDGE_DETECT_TICKS) sup->enable_read_high_ticks++;
    } else {
        sup->enable_read_high_ticks = 0;
        if (sup->enable_read_low_ticks < SUP_BRIDGE_DETECT_TICKS) sup->enable_read_low_ticks++;
    }
    if (sup->enable_read_high_ticks >= SUP_BRIDGE_DETECT_TICKS) sup->rail_bridged = 1;
    if (sup->enable_read_low_ticks  >= SUP_BRIDGE_DETECT_TICKS) sup->rail_bridged = 0;
}

// The whole standby decision: not bridged (and confirmed by settled PC4
// reads), button not held at power-on, and supervisor_may_sleep.
static uint8_t supervisor_should_enter_standby(const supervisor_t *sup, uint32_t now)
{
    if (sup->rail_bridged)                                         return 0;
    if (sup->enable_read_low_ticks < SUP_BRIDGE_DETECT_TICKS)      return 0;
    if (sup->sleep_disabled)                                       return 0;
    return supervisor_may_sleep(sup, now);
}

// The tick clock stops in standby, so drop any stale gesture count.
static void supervisor_prepare_for_sleep(supervisor_t *sup)
{
    sup->gesture_press_count = 0;
}

// The wake press may be over before clocks are back: count it as press one
// and mark the button down so the debouncer only sees the release.
static void supervisor_woke_from_sleep(supervisor_t *sup, uint32_t now)
{
    sup->button_raw = 1;
    sup->button_debounced = 1;
    sup->button_raw_changed_at = now;
    sup->button_pressed_at = now;
    sup->gesture_press_count = 1;
    sup->last_gesture_press_at = now;
    if (sup->standby_wakes < 255) sup->standby_wakes++;
}

#endif // SUPERVISOR_H
