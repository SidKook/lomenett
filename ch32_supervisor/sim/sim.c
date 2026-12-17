// sim.c -- runs the supervisor state machine on a PC against a simple RP
// model. Build and run: make && ./sim   (-v prints state changes)

#include <stdio.h>
#include <string.h>
#include "../supervisor.h"

// ---------------------------------------------------------------- RP model

typedef enum {
    RP_DOWN,              // no 3V3
    RP_BOOTING,           // loading OLED registers
    RP_WAIT_ACK,          // ready line high, waiting for the mirror ack
    RP_RELEASE_READY,     // got the ack, drop the ready line
    RP_RUN,
    RP_SHUTDOWN           // display-off sequence, then the double edge
} rp_state_t;

#define RP_BOOT_MS            300
#define RP_SHUTDOWN_MS        200
#define RP_PULSE_HALF_MS      150   // half-period of the shutdown double pulse
#define RP_PRESS_HISTORY        8

typedef struct {
    rp_state_t state;
    uint8_t    ready_line_out;
    uint32_t   state_entered_at;
    uint8_t    mirror_previous;
    int        press_count;
    uint32_t   press_times[RP_PRESS_HISTORY];
    int        press_index;
    int        got_ack;
} rp_model_t;

static void rp_init(rp_model_t *rp) { memset(rp, 0, sizeof(*rp)); rp->state = RP_DOWN; }

static void rp_tick(rp_model_t *rp, uint8_t rail_3v3_on, uint8_t mirror_in, uint32_t now)
{
    if (!rail_3v3_on) { rp_init(rp); return; }
    if (rp->state == RP_DOWN) {
        rp->state = RP_BOOTING;
        rp->state_entered_at = now;
    }

    uint8_t mirror_rising_edge = (mirror_in && !rp->mirror_previous);
    rp->mirror_previous = mirror_in;

    switch (rp->state) {
    case RP_BOOTING:
        if (now - rp->state_entered_at >= RP_BOOT_MS) {
            rp->ready_line_out = 1;          // "OLED ready"
            rp->state = RP_WAIT_ACK;
            rp->state_entered_at = now;
        }
        break;

    case RP_WAIT_ACK:
        if (mirror_rising_edge) {
            rp->got_ack = 1;
            rp->state = RP_RELEASE_READY;
            rp->state_entered_at = now;
        }
        break;

    case RP_RELEASE_READY:
        rp->ready_line_out = 0;
        rp->state = RP_RUN;
        rp->state_entered_at = now;
        break;

    case RP_RUN:
        if (mirror_rising_edge) {
            rp->press_count++;
            rp->press_times[rp->press_index % RP_PRESS_HISTORY] = now;
            rp->press_index++;
            if (rp->press_index >= 5) {
                uint32_t fifth_last_press = rp->press_times[(rp->press_index - 5) % RP_PRESS_HISTORY];
                if (now - fifth_last_press < 2000) {     // five quick presses = power off
                    rp->state = RP_SHUTDOWN;
                    rp->state_entered_at = now;
                }
            }
        }
        break;

    case RP_SHUTDOWN: {
        // "cut power" = two rising edges: low, high, low, high (held)
        uint32_t elapsed = now - rp->state_entered_at;
        if      (elapsed < RP_SHUTDOWN_MS)                      rp->ready_line_out = 0;
        else if (elapsed < RP_SHUTDOWN_MS + RP_PULSE_HALF_MS)   rp->ready_line_out = 1;
        else if (elapsed < RP_SHUTDOWN_MS + 2*RP_PULSE_HALF_MS) rp->ready_line_out = 0;
        else                                                    rp->ready_line_out = 1;
        break;
    }

    default:
        break;
    }
}

// ------------------------------------------------------------- test harness

static supervisor_t sup;
static rp_model_t   rp;
static uint32_t     now_ms;
static uint8_t      button_down;
static int          failures;
static int          verbose;

// Tests needing a misbehaving RP disable the model and drive PC1 by hand.
static int     rp_model_enabled;
static uint8_t manual_ready_line;

static const char *state_name(supervisor_state_t state)
{
    switch (state) {
    case SUP_OFF:       return "OFF";
    case SUP_WAIT_OLED: return "WAIT_OLED";
    case SUP_VBAT_ACK:  return "VBAT_ACK";
    case SUP_ON:        return "ON";
    case SUP_SHUTDOWN:  return "SHUTDOWN";
    }
    return "?";
}

// Standby model, off unless a test turns it on. The decisions (bridge
// detection, the standby gate) are the real ones from supervisor.h, called in
// the same order as main() in lomenett_ch32_power.c. Only the hardware is
// modelled here: PC4's reading, the EXTI2 wake on a PA2 falling edge, and the
// tick clock (now_ms) stopping while asleep.
static int      sleep_model_enabled;
static uint8_t  rt_en_bridged_hw;     // solder bridge: PC4 reads high while off
static int      pc4_settle_loops;     // PC4 still reads high this many loops after 3V3 off
static int      rail_off_loops;       // awake loops since 3V3 went off
static int      slept_before_pc4_settled;
static uint8_t  chip_asleep;
static uint8_t  button_seen_down;     // for the falling-edge wake
static int      sleep_count, wake_count, power_on_count, bad_sleep_entries;
static uint8_t  rail_was_on;

// Rules checked on every tick (counted, the tests check the counts).
static int      asleep_with_power;    // asleep while 3V3 or VBAT on, or RP not down
static int      vbat_without_3v3;     // panel power with no logic power

// Real PC1 may stay high for a while after 3V3 drops (the shutdown pulse ends
// high). The RP model drops it instantly, so this holds the last level.
static uint32_t wall_ms;              // keeps running while the chip sleeps
static uint32_t pc1_linger_ms;
static uint8_t  pc1_last_rp_level;
static uint32_t rail_off_wall_ms;

static void run_for(uint32_t ms)
{
    for (uint32_t elapsed = 0; elapsed < ms; elapsed += SUP_TICK_MS, wall_ms += SUP_TICK_MS) {
        if (sleep_model_enabled && chip_asleep) {
            uint8_t wake_edge = button_down && !button_seen_down;
            button_seen_down = button_down;
            if (rp_model_enabled) rp_tick(&rp, sup.out.rail_3v3_enable, sup.out.mirror_line, now_ms);
            if (sup.out.rail_3v3_enable || sup.out.vbat_enable || rp.state != RP_DOWN)
                asleep_with_power++;
            if (!wake_edge) continue;              // asleep: clock stopped, nothing runs
            chip_asleep = 0;
            wake_count++;
            supervisor_woke_from_sleep(&sup, now_ms);
            if (verbose) printf("      %6ums  woke on button\n", now_ms);
            // firmware `continue`s straight into a normal loop pass: fall through
        }
        button_seen_down = button_down;

        supervisor_inputs_t inputs;
        inputs.button_pressed  = button_down;
        inputs.ready_line_high = rp_model_enabled ? rp.ready_line_out : manual_ready_line;
        if (rp_model_enabled && !sup.out.rail_3v3_enable &&
            wall_ms - rail_off_wall_ms < pc1_linger_ms)
            inputs.ready_line_high = pc1_last_rp_level;
        inputs.now_ms          = now_ms;

        supervisor_state_t before = sup.state;
        supervisor_tick(&sup, &inputs);
        if (rp_model_enabled) rp_tick(&rp, sup.out.rail_3v3_enable, sup.out.mirror_line, now_ms);
        if (sup.out.rail_3v3_enable) pc1_last_rp_level = rp.ready_line_out;
        else if (rail_was_on)        rail_off_wall_ms = wall_ms;
        if (sup.out.vbat_enable && !sup.out.rail_3v3_enable) vbat_without_3v3++;

        if (verbose && sup.state != before)
            printf("      %6ums  %-9s -> %-9s  rt=%d ap=%d\n", now_ms, state_name(before),
                   state_name(sup.state), sup.out.rail_3v3_enable, sup.out.vbat_enable);

        if (sup.out.rail_3v3_enable && !rail_was_on) power_on_count++;
        rail_was_on = sup.out.rail_3v3_enable;

        if (sleep_model_enabled) {
            // PC4 while off: pulled down, unless the bridge holds it high.
            // Just after being driven high it takes a few loops to fall.
            uint8_t pc4_high = 0;
            if (sup.out.rail_3v3_enable) rail_off_loops = 0;
            else pc4_high = rt_en_bridged_hw || rail_off_loops++ < pc4_settle_loops;
            supervisor_note_rt_en(&sup, pc4_high);
            if (supervisor_should_enter_standby(&sup, now_ms)) {
                if (rail_off_loops < pc4_settle_loops + SUP_BRIDGE_DETECT_TICKS)
                    slept_before_pc4_settled++;
                // Outputs freeze through standby, so they must all be off now.
                if (sup.out.rail_3v3_enable || sup.out.vbat_enable || sup.out.mirror_line ||
                    sup.state != SUP_OFF)
                    bad_sleep_entries++;
                supervisor_prepare_for_sleep(&sup);
                chip_asleep = 1;
                sleep_count++;
                if (verbose) printf("      %6ums  standby\n", now_ms);
                continue;                          // no Delay_Ms: clock stops here
            }
        }

        now_ms += SUP_TICK_MS;
    }
}

static void press(void)          { button_down = 1; run_for(60); button_down = 0; run_for(60); }
static void hold(uint32_t ms)    { button_down = 1; run_for(ms); button_down = 0; run_for(60); }

static void check(const char *description, int passed)
{
    printf("    %-52s %s\n", description, passed ? "ok" : "FAILED");
    if (!passed) failures++;
}

static void begin_test(const char *name, int rail_bridged)
{
    printf("\n%s\n", name);
    now_ms = 0; button_down = 0; rp_model_enabled = 1; manual_ready_line = 0;
    sleep_model_enabled = 0; chip_asleep = 0; button_seen_down = 0;
    sleep_count = wake_count = power_on_count = bad_sleep_entries = 0;
    asleep_with_power = vbat_without_3v3 = 0;
    pc4_settle_loops = 0; rail_off_loops = 0; slept_before_pc4_settled = 0;
    wall_ms = 0; pc1_linger_ms = 0; pc1_last_rp_level = 0; rail_off_wall_ms = 0;
    supervisor_init(&sup, rail_bridged);
    rail_was_on = sup.out.rail_3v3_enable;
    rp_init(&rp);
}

// Like begin_test, but with the real main-loop standby behaviour switched on.
// bridged = RT_EN solder bridge present; held = button held at power-on.
static void begin_sleep_test(const char *name, int bridged, int held)
{
    begin_test(name, bridged);
    sleep_model_enabled = 1;
    rt_en_bridged_hw = bridged;        // begin_test passed it to supervisor_init too
    sup.sleep_disabled = held;         // as main() does from the reset reading
}

static void idle_past_boot_grace(void) { run_for(SUP_BOOT_GRACE_MS + 200); }

// ------------------------------------------------------------------- tests

static void test_bench_boot(void)
{
    begin_test("bench boot, RT_EN bridged", 1);
    run_for(1000);
    check("supervisor reaches ON", sup.state == SUP_ON);
    check("VBAT enabled", sup.out.vbat_enable == 1);
    check("RP got its ack", rp.got_ack == 1);
    check("PC1 released after handshake", rp.ready_line_out == 0);
    run_for(SUP_SHUTDOWN_DOUBLE_EDGE_MS + 500);
    check("boot edge not acked twice (no phantom press)", rp.press_count == 0);
}

static void test_cold_boot(void)
{
    begin_test("cold boot, gesture power-on", 0);
    run_for(200);
    check("starts off", sup.state == SUP_OFF && sup.out.rail_3v3_enable == 0);

    for (int i = 0; i < 4; i++) press();
    check("four presses is not enough", sup.out.rail_3v3_enable == 0);

    press();
    check("fifth press turns 3V3 on", sup.out.rail_3v3_enable == 1);

    run_for(1000);
    check("handshake completes to ON", sup.state == SUP_ON);
    check("VBAT enabled", sup.out.vbat_enable == 1);
}

// Regression: a level-triggered ready line read the stuck boot pulse as "shut down".
static void test_ready_stuck_high(void)
{
    begin_test("PC1 left high after boot must not shut down", 1);
    rp_model_enabled = 0;

    manual_ready_line = 1;
    run_for(1000);
    check("handshake still completed", sup.state == SUP_ON);
    check("VBAT came up", sup.out.vbat_enable == 1);

    run_for(3000);
    check("still ON after 3s of PC1 stuck high", sup.state == SUP_ON);
    check("power still up", sup.out.rail_3v3_enable == 1 && sup.out.vbat_enable == 1);

    manual_ready_line = 0; run_for(50);
    manual_ready_line = 1; run_for(30); manual_ready_line = 0; run_for(30); manual_ready_line = 1; run_for(50);
    check("a fresh double edge does trigger shutdown", sup.state != SUP_ON);
}

static void test_shutdown(void)
{
    begin_test("shutdown via five presses", 1);
    run_for(1000);
    check("up and running", sup.state == SUP_ON);

    for (int i = 0; i < 5; i++) press();
    check("RP started its shutdown", rp.state == RP_SHUTDOWN);

    run_for(100);
    while (sup.state == SUP_ON && now_ms < 5000) run_for(SUP_TICK_MS);
    check("VBAT dropped first", sup.out.vbat_enable == 0 && sup.out.rail_3v3_enable == 1);

    run_for(SUP_VBAT_OFF_BEFORE_3V3_MS + 20);
    check("then logic rail dropped", sup.out.rail_3v3_enable == 0);
    check("back to OFF", sup.state == SUP_OFF);
}

static void test_failsafe(void)
{
    begin_test("failsafe long press", 1);
    run_for(1000);
    check("up and running", sup.state == SUP_ON);

    hold(SUP_FAILSAFE_HOLD_MS + 200);
    run_for(SUP_VBAT_OFF_BEFORE_3V3_MS + 50);
    check("power cut by long press", sup.out.rail_3v3_enable == 0 && sup.out.vbat_enable == 0);
    check("back to OFF", sup.state == SUP_OFF);
}

// The shutdown double pulse cuts power in every powered state, like the
// failsafe: the CH32 may be out of step with the RP (missed boot edge).
static void test_shutdown_any_powered_state(void)
{
    begin_test("shutdown double pulse in WAIT_OLED / VBAT_ACK", 0);
    rp_model_enabled = 0;
    for (int i = 0; i < 5; i++) press();
    run_for(200);
    check("waiting for the OLED edge", sup.state == SUP_WAIT_OLED);
    manual_ready_line = 1; run_for(30); manual_ready_line = 0; run_for(30); manual_ready_line = 1; run_for(30);
    run_for(SUP_VBAT_OFF_BEFORE_3V3_MS + 50);
    check("double pulse in WAIT_OLED cuts power", sup.state == SUP_OFF && sup.out.rail_3v3_enable == 0);
    check("VBAT off again", sup.out.vbat_enable == 0);

    begin_test("shutdown double pulse during the boot ack", 1);
    rp_model_enabled = 0;
    run_for(100);
    manual_ready_line = 1; run_for(60);                                   // first edge: handshake
    check("first edge starts the handshake at once", sup.state == SUP_VBAT_ACK && sup.out.vbat_enable);
    manual_ready_line = 0; run_for(30); manual_ready_line = 1; run_for(30);
    manual_ready_line = 0; run_for(30); manual_ready_line = 1; run_for(30);
    run_for(SUP_VBAT_OFF_BEFORE_3V3_MS + 50);
    check("double pulse in VBAT_ACK cuts power", sup.state == SUP_OFF && sup.out.rail_3v3_enable == 0);
}

static void test_mirror_without_oled(void)
{
    begin_test("buttons mirror while OLED handshake is pending", 0);
    rp_model_enabled = 0;              // RP hangs during boot
    manual_ready_line = 0;

    for (int i = 0; i < 5; i++) press();
    check("3V3 on, waiting on the RP", sup.state == SUP_WAIT_OLED);

    int mirror_seen = 0;
    button_down = 1; run_for(60);
    for (int i = 0; i < 20; i++) { if (sup.out.mirror_line) mirror_seen = 1; run_for(SUP_TICK_MS); }
    button_down = 0; run_for(120);
    check("press still mirrored to the RP", mirror_seen == 1);
    check("no VBAT without the handshake", sup.out.vbat_enable == 0);
}

static void test_gesture_timeout(void)
{
    begin_test("slow presses do not power on", 0);
    for (int i = 0; i < 4; i++) press();
    run_for(SUP_GESTURE_MAX_GAP_MS + 200);
    press();
    check("still off", sup.state == SUP_OFF && sup.out.rail_3v3_enable == 0);
    press(); press(); press();
    check("still off after 3 more", sup.out.rail_3v3_enable == 0);
    press();
    check("fifth in the new run powers on", sup.out.rail_3v3_enable == 1);
}

// USB reflash reboots the RP while ON: its lone boot edge must not cut power.
static void test_rp_reboot(void)
{
    begin_test("RP reboots underneath a running supervisor (reflash)", 0);
    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("up and running", sup.state == SUP_ON);

    rp_init(&rp);
    run_for(RP_BOOT_MS + SUP_SHUTDOWN_DOUBLE_EDGE_MS + 400);   // reboot ack waits out the window
    check("supervisor stayed ON", sup.state == SUP_ON);
    check("rails untouched", sup.out.rail_3v3_enable == 1 && sup.out.vbat_enable == 1);
    check("RP's handshake was acked", rp.got_ack == 1);
    check("RP is running again", rp.state == RP_RUN);

    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("five presses still shut it down", sup.state == SUP_OFF && sup.out.rail_3v3_enable == 0);
}

static void test_mirror_level(void)
{
    begin_test("button mirrored as a level", 0);
    button_down = 1; run_for(100);
    check("held while OFF: mirror stays low", sup.out.mirror_line == 0);
    button_down = 0; run_for(100);
    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("up and running", sup.state == SUP_ON);
    button_down = 1; run_for(100);
    check("held while ON: mirror high after debounce", sup.out.mirror_line == 1);
    run_for(2000);
    check("still high two seconds in (a level, not a pulse)", sup.out.mirror_line == 1);
    button_down = 0; run_for(100);
    check("released: mirror low", sup.out.mirror_line == 0);
}

// The tick clock stops in sleep, so "sleeping" here is just a may_sleep check.
static void test_sleep_gate(void)
{
    begin_test("standby only when idle, never in the boot grace", 0);
    run_for(1000);
    check("idle but inside boot grace: awake", !supervisor_may_sleep(&sup, now_ms));
    run_for(SUP_BOOT_GRACE_MS);
    check("idle after grace: may sleep", supervisor_may_sleep(&sup, now_ms));

    button_down = 1; run_for(10);
    check("button down: awake", !supervisor_may_sleep(&sup, now_ms));
    button_down = 0; run_for(60);

    supervisor_prepare_for_sleep(&sup);
    supervisor_woke_from_sleep(&sup, now_ms); run_for(5);   // tap already over at wake
    check("lone wake press: stays up for more", !supervisor_may_sleep(&sup, now_ms));
    run_for(SUP_GESTURE_MAX_GAP_MS + 50);
    check("nothing followed: back to sleep", supervisor_may_sleep(&sup, now_ms));
    check("still off", sup.out.rail_3v3_enable == 0);

    supervisor_prepare_for_sleep(&sup);
    button_down = 1; supervisor_woke_from_sleep(&sup, now_ms); run_for(60);   // still held at wake
    button_down = 0; run_for(60);
    for (int i = 0; i < 3; i++) press();
    check("wake + 3: not yet, and not sleepy",
          sup.out.rail_3v3_enable == 0 && !supervisor_may_sleep(&sup, now_ms));
    press();
    check("wake + 4 more powers on", sup.out.rail_3v3_enable == 1);
    check("powered: never sleeps", !supervisor_may_sleep(&sup, now_ms));
    run_for(1000);
    check("ON: never sleeps", sup.state == SUP_ON && !supervisor_may_sleep(&sup, now_ms));
}

// Presses before a sleep must not count toward the five after waking.
static void test_sleep_clears_gesture(void)
{
    begin_test("sleep forgets a half-finished gesture", 0);
    run_for(SUP_BOOT_GRACE_MS + 100);
    press(); press();
    run_for(SUP_GESTURE_MAX_GAP_MS + 50);
    check("gap expired: may sleep", supervisor_may_sleep(&sup, now_ms));
    supervisor_prepare_for_sleep(&sup);
    supervisor_woke_from_sleep(&sup, now_ms); run_for(60);
    for (int i = 0; i < 3; i++) press();
    check("wake + 3 is not five", sup.out.rail_3v3_enable == 0);
    press();
    check("wake + 4 powers on", sup.out.rail_3v3_enable == 1);
}

// ------------------------------------------------- deep sleep (standby) tests

static void test_deep_sleep_when_idle(void)
{
    begin_sleep_test("deep sleep: off and idle -> standby, stays there", 0, 0);
    run_for(SUP_BOOT_GRACE_MS - 200);
    check("awake during the 10 s boot grace (SWIO window)", sleep_count == 0);
    run_for(400);
    check("in standby once the grace is over", chip_asleep && sleep_count == 1);
    check("everything off when it went to sleep", bad_sleep_entries == 0);

    // A minute of silence, with junk on PC1 the whole time: only PA2 can wake it.
    rp_model_enabled = 0;
    for (int i = 0; i < 600; i++) { manual_ready_line = !manual_ready_line; run_for(100); }
    manual_ready_line = 0;
    check("still asleep after 60 s of noise on PC1", chip_asleep && wake_count == 0);
    check("RP never got power", power_on_count == 0 && sup.out.rail_3v3_enable == 0);
}

static void test_one_press_wakes_but_no_power(void)
{
    begin_sleep_test("deep sleep: one press wakes the CH32, not the RP", 0, 0);
    idle_past_boot_grace();
    check("asleep", chip_asleep);

    press();
    check("press woke it", !chip_asleep && wake_count == 1);
    check("but 3V3 stays off (needs five)", sup.out.rail_3v3_enable == 0);

    run_for(SUP_GESTURE_MAX_GAP_MS + 200);
    check("nothing followed: back in standby", chip_asleep && sleep_count == 2);
    check("RP never got power", power_on_count == 0);
    check("everything off at every sleep", bad_sleep_entries == 0);
}

static void test_five_presses_from_sleep(void)
{
    begin_sleep_test("deep sleep: five presses from standby power the RP", 0, 0);
    idle_past_boot_grace();
    check("asleep", chip_asleep);

    for (int i = 0; i < 4; i++) press();
    check("wake + 3 more: still no power", sup.out.rail_3v3_enable == 0 && !chip_asleep);
    press();
    check("fifth press turns 3V3 on", sup.out.rail_3v3_enable == 1 && power_on_count == 1);

    int sleeps_before = sleep_count;
    run_for(1000);
    check("handshake with the RP reaches ON", sup.state == SUP_ON && rp.got_ack);
    run_for(30000);
    check("never sleeps while the RP is on (30 s)", sleep_count == sleeps_before && !chip_asleep);
}

static void test_shutdown_then_sleep(void)
{
    begin_sleep_test("deep sleep: after power-off it goes back to standby", 0, 0);
    idle_past_boot_grace();
    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("up and running", sup.state == SUP_ON);

    for (int i = 0; i < 5; i++) press();      // RP sees five, sends the double pulse
    run_for(3000);
    check("power cut", sup.state == SUP_OFF && sup.out.rail_3v3_enable == 0);
    check("back in standby", chip_asleep);
    check("everything off at every sleep", bad_sleep_entries == 0);

    for (int i = 0; i < 5; i++) press();
    check("five presses bring it back", sup.out.rail_3v3_enable == 1 && power_on_count == 2);
}

static void test_no_sleep_when_bridged(void)
{
    begin_sleep_test("deep sleep: never with RT_EN bridged (flashing)", 1, 0);
    run_for(1000);
    check("bridged boot comes straight up", sup.state == SUP_ON);
    for (int i = 0; i < 5; i++) press();
    run_for(3000);
    check("shut down to OFF", sup.state == SUP_OFF);
    run_for(30000);
    check("but never sleeps (SWIO stays alive)", sleep_count == 0 && !chip_asleep);
}

static void test_no_sleep_when_held_at_power_on(void)
{
    begin_sleep_test("deep sleep: never if the button was held at power-on", 0, 1);
    run_for(30000);
    check("off and idle for 30 s, still awake", sleep_count == 0 && !chip_asleep);
    check("and still off", power_on_count == 0);
}

// ------------------------------------------------ wake report (boot ack)

// Five presses, then time the mirror line's boot ack the way the RP does.
// Returns the ack length in ms, or -1 if the handshake never finished.
static int power_on_and_time_ack(void)
{
    for (int i = 0; i < 5; i++) press();
    int ack_ms = 0;
    for (int t = 0; t < 5000 && sup.state != SUP_ON; t += SUP_TICK_MS) {
        run_for(SUP_TICK_MS);
        if (sup.out.mirror_line) ack_ms += SUP_TICK_MS;
    }
    return sup.state == SUP_ON ? ack_ms : -1;
}

static int ack_says(int ack_ms, int wakes)
{
    int expected = SUP_WAKE_REPORT_BASE_MS + SUP_WAKE_REPORT_MS_PER_WAKE * wakes;
    return ack_ms >= expected - SUP_TICK_MS && ack_ms <= expected + SUP_TICK_MS;
}

static void test_wake_report(void)
{
    begin_sleep_test("wake report: slept, woken by the first power-on press", 0, 0);
    idle_past_boot_grace();
    check("asleep", chip_asleep);
    int ack = power_on_and_time_ack();
    check("boot ack reports 1 wake", ack_says(ack, 1));

    for (int i = 0; i < 5; i++) press();          // power off
    run_for(3000);
    check("back in standby", chip_asleep);
    press(); run_for(SUP_GESTURE_MAX_GAP_MS + 200);   // two stray taps while off
    press(); run_for(SUP_GESTURE_MAX_GAP_MS + 200);
    check("asleep again after the taps", chip_asleep);
    ack = power_on_and_time_ack();
    check("next boot reports 3 (count restarted)", ack_says(ack, 3));

    begin_sleep_test("wake report: never slept (held at power-on)", 0, 1);
    idle_past_boot_grace();
    check("awake", !chip_asleep);
    ack = power_on_and_time_ack();
    check("boot ack reports 0 wakes", ack_says(ack, 0));

    begin_sleep_test("wake report: capped at the maximum", 0, 0);
    idle_past_boot_grace();
    for (int i = 0; i < SUP_WAKE_REPORT_MAX + 20; i++) { press(); run_for(SUP_GESTURE_MAX_GAP_MS + 200); }
    ack = power_on_and_time_ack();
    check("reports the cap, handshake still completes", ack_says(ack, SUP_WAKE_REPORT_MAX));

    begin_test("wake report: RP reboot ack stays short", 1);
    run_for(1000);
    rp_model_enabled = 0; manual_ready_line = 0; run_for(200);
    manual_ready_line = 1; run_for(50); manual_ready_line = 0;
    int reboot_ack = 0;
    for (int t = 0; t < 1000; t += SUP_TICK_MS) { run_for(SUP_TICK_MS); if (sup.out.mirror_line) reboot_ack += SUP_TICK_MS; }
    check("lone edge while ON: plain 100 ms ack", reboot_ack >= SUP_ACK_PULSE_MS - SUP_TICK_MS && reboot_ack <= SUP_ACK_PULSE_MS + SUP_TICK_MS);
}

// ------------------------------------------- "never stuck off" tests

// The hardware race: a press landing as the chip enters standby can be
// flushed with the stale events, so it wakes nothing. Must cost one press,
// never leave the chip stuck asleep.
static void test_lost_wake_press(void)
{
    begin_sleep_test("never stuck: a press lost while entering sleep", 0, 0);
    idle_past_boot_grace();
    check("asleep", chip_asleep);

    button_seen_down = 1; button_down = 1; run_for(100);    // edge swallowed
    check("lost press: still asleep (as on hardware)", chip_asleep);
    button_down = 0; run_for(200);
    check("release alone does not wake it", chip_asleep);

    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("next five presses still power on", sup.state == SUP_ON && rp.got_ack);
}

// The shutdown pulse ends with PC1 high; on hardware it can stay high a
// moment after 3V3 drops. That must not block sleep or the next power-on.
static void test_pc1_high_at_power_cut(void)
{
    begin_sleep_test("never stuck: PC1 still high when power is cut", 0, 0);
    pc1_linger_ms = 500;
    idle_past_boot_grace();
    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("up and running", sup.state == SUP_ON);

    for (int i = 0; i < 5; i++) press();
    run_for(3000);
    check("off", sup.state == SUP_OFF && sup.out.rail_3v3_enable == 0);
    check("asleep", chip_asleep);

    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("powers on again, handshake completes", sup.state == SUP_ON && rp.got_ack);
    check("RP off whenever the CH32 slept", asleep_with_power == 0);
}

// Random soak: hundreds of on -> off -> (maybe sleep) -> on cycles with
// random press timing, random idle times, stray presses, and every way of
// turning off. Fixed seed, so a failure can be replayed.
static uint32_t rng_state;
static uint32_t rnd(uint32_t lo, uint32_t hi)
{
    rng_state = rng_state * 1664525u + 1013904223u;
    return lo + (rng_state >> 8) % (hi - lo + 1);
}
// Press-to-press stays under SUP_GESTURE_MAX_GAP_MS (400 + 1500 < 2000).
static void press_random(void)
{
    button_down = 1; run_for(rnd(50, 400));
    button_down = 0; run_for(rnd(80, 1500));
}
static void press_quick(void)        // five of these fit the RP's 2 s window
{
    button_down = 1; run_for(rnd(50, 150));
    button_down = 0; run_for(rnd(80, 200));
}

static void test_soak_power_cycles(void)
{
    const int cycles = 500;
    const char *off_way[] = { "RP shutdown (5 presses)", "8 s failsafe hold",
                              "RP reboot, then RP shutdown", "RP hung at boot, failsafe" };
    begin_sleep_test("never stuck: 500 random power cycles through off and deep sleep", 0, 0);
    rng_state = 20261129;
    idle_past_boot_grace();

    int not_on = 0, on_early = 0, not_off = 0, hung_wrong = 0, first_bad = -1;
    int cycles_from_sleep = 0;
    int by_way[4] = {0};

    for (int c = 0; c < cycles; c++) {
        int bad = 0;
        int way = rnd(0, 3);
        by_way[way]++;
        pc1_linger_ms = rnd(0, 1) ? rnd(0, 300) : 0;
        pc4_settle_loops = rnd(0, 8);        // >= 5 briefly looks like the bridge

        // Stray presses, then leave it alone long enough that they expire.
        int stray = rnd(0, 4);
        for (int i = 0; i < stray; i++) press_random();
        run_for(rnd(SUP_GESTURE_MAX_GAP_MS + 100, 15000));
        if (chip_asleep) cycles_from_sleep++;

        // Power on: five presses with random timing.
        if (way == 3) { rp_model_enabled = 0; manual_ready_line = 0; }
        for (int i = 0; i < 4; i++) press_random();
        if (sup.out.rail_3v3_enable) { on_early++; bad = 1; }
        press_random();
        if (!sup.out.rail_3v3_enable) { not_on++; bad = 1; }

        if (way == 3) {
            run_for(2000);
            if (sup.state != SUP_WAIT_OLED || sup.out.vbat_enable) { hung_wrong++; bad = 1; }
            button_down = 1; run_for(SUP_FAILSAFE_HOLD_MS + rnd(100, 1000)); button_down = 0;
            rp_model_enabled = 1;
        } else {
            run_for(1500);
            if (sup.state != SUP_ON || !rp.got_ack) { not_on++; bad = 1; }
            if (way == 2) {
                rp_init(&rp);                       // USB reflash while on
                run_for(RP_BOOT_MS + SUP_SHUTDOWN_DOUBLE_EDGE_MS + 500);
                if (sup.state != SUP_ON) { not_on++; bad = 1; }
            }
            if (way == 1) {
                button_down = 1; run_for(SUP_FAILSAFE_HOLD_MS + rnd(100, 1000)); button_down = 0;
            } else {
                for (int i = 0; i < 5; i++) press_quick();
            }
        }

        run_for(1500);
        if (sup.state != SUP_OFF || sup.out.rail_3v3_enable || sup.out.vbat_enable) { not_off++; bad = 1; }

        if (bad && first_bad < 0) {
            first_bad = c;
            printf("      first bad cycle %d: off via %s, %d stray presses, PC1 linger %ums\n",
                   c, off_way[way], stray, pc1_linger_ms);
        }
    }

    printf("      %d cycles (%d started from deep sleep), %d sleeps, %d wakes\n",
           cycles, cycles_from_sleep, sleep_count, wake_count);
    printf("      off via: shutdown %d, failsafe %d, reboot+shutdown %d, hung RP %d\n",
           by_way[0], by_way[1], by_way[2], by_way[3]);
    check("always powered on after five presses", not_on == 0);
    check("never powered on before the fifth press", on_early == 0);
    check("every way of turning off really cut power", not_off == 0);
    check("hung RP: 3V3 on, panel off, until failsafe", hung_wrong == 0);
    check("RP off on every tick the CH32 slept", asleep_with_power == 0);
    check("panel power never on without 3V3", vbat_without_3v3 == 0);
    check("everything off at every sleep entry", bad_sleep_entries == 0);
    check("never slept before PC4 settled (5 low reads)", slept_before_pc4_settled == 0);
    check("most cycles really went through deep sleep", cycles_from_sleep > cycles / 2);
}

// After 3V3 goes off, PC4 (just driven high) needs a moment to fall. Slow
// enough and it briefly looks like the RT_EN bridge: that must only delay
// sleep, never block it for good or let it sleep on an unsettled pin.
static void test_pc4_slow_to_fall(void)
{
    begin_sleep_test("standby gate: PC4 slow to fall after power-off", 0, 0);
    pc4_settle_loops = 8;               // 40 ms: longer than the 5-read detector
    idle_past_boot_grace();
    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("up and running", sup.state == SUP_ON);

    for (int i = 0; i < 5; i++) press();
    run_for(RP_SHUTDOWN_MS + 2*RP_PULSE_HALF_MS + SUP_VBAT_OFF_BEFORE_3V3_MS + 100);
    check("off", sup.state == SUP_OFF && sup.out.rail_3v3_enable == 0);
    run_for(1000);
    check("asleep once PC4 settled low", chip_asleep);
    check("never slept on an unsettled PC4", slept_before_pc4_settled == 0);
    check("not stuck thinking it is bridged", sup.rail_bridged == 0);

    for (int i = 0; i < 5; i++) press();
    run_for(1000);
    check("five presses power it back on", sup.state == SUP_ON && rp.got_ack);
}

int main(int argc, char **argv)
{
    verbose = (argc > 1 && strcmp(argv[1], "-v") == 0);

    printf("Lomenett power supervisor simulation\n");
    printf("tick %dms, gesture %d presses within %dms, failsafe %dms\n",
           SUP_TICK_MS, SUP_GESTURE_PRESS_COUNT, SUP_GESTURE_MAX_GAP_MS, SUP_FAILSAFE_HOLD_MS);

    test_bench_boot();
    test_cold_boot();
    test_ready_stuck_high();
    test_rp_reboot();
    test_mirror_level();
    test_shutdown();
    test_failsafe();
    test_shutdown_any_powered_state();
    test_mirror_without_oled();
    test_gesture_timeout();
    test_sleep_gate();
    test_sleep_clears_gesture();
    test_deep_sleep_when_idle();
    test_one_press_wakes_but_no_power();
    test_five_presses_from_sleep();
    test_shutdown_then_sleep();
    test_no_sleep_when_bridged();
    test_no_sleep_when_held_at_power_on();
    test_wake_report();
    test_lost_wake_press();
    test_pc1_high_at_power_cut();
    test_pc4_slow_to_fall();
    test_soak_power_cycles();

    printf("\n%s\n", failures ? "SOME CHECKS FAILED" : "all checks passed");
    return failures != 0;
}
